#include "vfs/gamebanana_install.h"

#include "base/config.h"
#include "base/file.h"
#include "base/sha256.h"
#include "formats/json.h"
#include "platform/launcher.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <set>

namespace gt3r::gb {
namespace {
namespace fs = std::filesystem;
using json::Value;
fs::path path(const std::string& s) {
    return fs::path(std::u8string(s.begin(), s.end()));
}
std::string utf8(const fs::path& p) {
    auto s = p.generic_u8string();
    return {s.begin(), s.end()};
}
ByteSpan bytes(std::string_view s) {
    return {reinterpret_cast<const u8*>(s.data()), s.size()};
}
bool present(const fs::path& p) {
    return fs::exists(fs::symlink_status(p));
}
void directory(const fs::path& p) {
    if (!present(p)) fs::create_directory(p);
    if (!fs::is_directory(fs::symlink_status(p))) throw FormatError("Unsafe folder: " + utf8(p));
}
fs::path records(const std::string& data, int game) {
    auto root = path(data) / "gamebanana";
    directory(root);
    auto dir = root / std::to_string(game);
    directory(dir);
    return dir;
}
std::string small(const fs::path& p) {
    if (!fs::is_regular_file(fs::symlink_status(p)) || fs::file_size(p) > 128 * 1024)
        throw FormatError("Unsafe or oversized metadata: " + utf8(p));
    auto data = read_host_file(utf8(p));
    if (!data) throw FormatError("Cannot read " + utf8(p));
    return {data->begin(), data->end()};
}
IniDocument manifest(const fs::path& dir) {
    if (!fs::is_directory(fs::symlink_status(dir))) throw FormatError("Unsafe mod folder.");
    return IniDocument::parse(present(dir / "mod.ini") ? small(dir / "mod.ini") : "");
}

void validate(const ZipArchive& zip) {
    std::set<std::string> names;
    u64 total = 0, compressed = 0;
    unsigned manifests = 0;
    if (zip.entries().size() > 30000) throw FormatError("Too many archive entries.");
    for (auto& e : zip.entries()) {
        auto lower = to_lower(e.name);
        if (!safe_archive_path(e.name) || e.symlink || !names.insert(lower).second ||
            std::count(lower.begin(), lower.end(), '/') > 24)
            throw FormatError("Unsafe or duplicate ZIP path.");
        if (e.size > (512ull << 20) || (total += e.size) > (2ull << 30) || e.compressed > (512ull << 20) ||
            (compressed += e.compressed) > (512ull << 20) || e.size > (8ull << 20) + 250 * e.compressed)
            throw FormatError("Archive exceeds safe extraction limits.");
        for (auto part : split(lower, '/')) {
            if (part.empty()) continue;
            auto stem = part.substr(0, part.find('.'));
            if (part.back() == ' ' || part.back() == '.' || part.find_first_of("<>\"|?*") != part.npos || stem == "con" ||
                stem == "prn" || stem == "nul" || stem == "aux" ||
                (stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && isdigit(u8(stem[3]))))
                throw FormatError("Unsafe ZIP filename.");
            for (auto ext :
                 {".exe",  ".com", ".dll", ".so",  ".dylib", ".bundle",  ".app",     ".plugin", ".asi", ".bat", ".cmd",  ".ps1",
                  ".vbs",  ".msi", ".scr", ".lnk", ".url",   ".sh",      ".command", ".apk",    ".jar", ".js",  ".html", ".htm",
                  ".wasm", ".sys", ".pyd", ".ocx", ".cpl",   ".desktop", ".elf",     ".prx",    ".xex", ".hta", ".reg"})
                if (part.ends_with(ext) || part.find(".so.") != part.npos) throw FormatError("Executable or plug-in in ZIP.");
            if (part == "mod.ini" && ++manifests > 64) throw FormatError("Too many manifests.");
        }
    }
}

void check_magic(ByteSpan b) {
    if ((b.size() >= 2 && b[0] == 'M' && b[1] == 'Z') || has_magic(b, "\177ELF") || has_magic(b, "#!") ||
        (b.size() >= 4 && (rd32(b, 0) == 0xfeedface || rd32(b, 0) == 0xfeedfacf || rd32(b, 0) == 0xcafebabe ||
                           rd32(b, 0) == 0xcefaedfe || rd32(b, 0) == 0xcffaedfe || rd32(b, 0) == 0xbebafeca)))
        throw FormatError("Executable payload in ZIP.");
}

// Priority is written into mod.ini by the settings screen. Settings in config.ini
// stay keyed to the original folder. Protect every other file, including additions.
std::string fingerprint(Job& job, const fs::path& dir, bool incoming = false) {
    if (!fs::is_directory(fs::symlink_status(dir))) throw FormatError("Missing or linked mod folder.");
    std::map<std::string, std::string> hashes;
    u64 total = 0;
    size_t count = 0;
    for (auto& item : fs::recursive_directory_iterator(dir)) {
        job.check();
        auto name = utf8(item.path().lexically_relative(dir));
        if (++count > 60000 || name.size() > 1024 || fs::is_symlink(item.symlink_status()))
            throw FormatError("Unsafe local mod tree.");
        if (item.is_directory()) continue;
        if (!item.is_regular_file() || item.file_size() > (512ull << 20) || (total += item.file_size()) > (2ull << 30))
            throw FormatError("Unsupported local file.");
        if (name == "mod.ini") {
            auto text = small(item.path());
            if (incoming) check_magic(bytes(text));
            auto ini = IniDocument::parse(text);
            if (ini.get("mod", "pcsx2_folder")) throw FormatError("An online mod cannot register an external folder.");
            ini.remove("mod", "priority");
            if (auto s = ini.find("shader.parameters")) {
                for (auto& kv : s->entries)
                    ini.set("shader.parameters", kv.first, "");
            }
            // Only the player override is mutable. Defaults, options and bindings are package data.
            for (auto& section : ini.sections())
                if (option_id(section.name))
                    std::erase_if(section.entries, [](const auto& e) { return e.first == "value"; });
            auto normalized = ini.serialize();
            if (normalized != "[mod]\n\n" && !normalized.empty()) hashes[name] = sha256_hex(bytes(normalized));
            continue;
        }
        auto f = File::open(utf8(item.path()));
        if (!f) throw FormatError("Cannot read " + name);
        Sha256 hash;
        for (u64 pos = 0; pos < f->size();) {
            job.check();
            auto chunk = f->read_at(pos, size_t(std::min<u64>(256 << 10, f->size() - pos)));
            if (!pos && incoming) check_magic(chunk);
            hash.update(chunk);
            pos += chunk.size();
        }
        hashes[name] = sha256_hex(hash.finish());
    }
    Value tree = Value::empty_object();
    for (auto& [name, hash] : hashes)
        tree.set(name, Value::of_string(hash));
    return sha256_hex(bytes(tree.dump()));
}

// Check both when presenting the preview and immediately before committing it.
// A title or manifest ID can flag ambiguity, but only the receipt gives us ownership.
std::string external_conflict(Job& job, const fs::path& mods, const Installed& current, const fs::path& fresh,
                              const std::string& hash) {
    const auto ini = manifest(fresh);
    const auto id = ini.get("mod", "id"), title = ini.get("mod", "name");
    fs::path sample;
    for (auto& item : fs::recursive_directory_iterator(fresh)) {
        if (item.is_regular_file() && item.path().filename() != "mod.ini") {
            sample = item.path().lexically_relative(fresh);
            break;
        }
    }
    std::string possible;
    for (auto& existing : fs::directory_iterator(mods)) {
        job.check();
        auto folder = existing.path();
        const auto name = utf8(folder.filename());
        if (current.paths.count(name) || !fs::is_directory(existing.symlink_status())) continue;
        // An unrelated large texture pack or linked manifest must not prevent browsing.
        try {
            const auto old = manifest(folder);
            bool related = (id && !id->empty() && old.get("mod", "id") == id) ||
                           (title && !title->empty() && old.get("mod", "name") == title);
            if (related) possible = "Possible match in mods/" + name;
            if ((related || (!sample.empty() && present(folder / sample))) && fingerprint(job, folder) == hash)
                return "Already installed externally in mods/" + name;
        } catch (const std::exception&) {
            job.check();
        }
    }
    return possible;
}

// Saving settings through IniDocument rewrites the file in canonical form.
// Protect comments and other non-setting edits that would be lost on a rewrite.
std::string extra_text(const fs::path& dir) {
    if (!present(dir / "mod.ini")) return {};
    auto text = small(dir / "mod.ini");
    std::string extra;
    for (auto line : split(text, '\n')) {
        line = trim(line);
        if (line.empty()) continue;
        if (line.front() == '[' && line.back() == ']') continue;
        if (line.front() != ';' && line.front() != '#' && line.find('=') != line.npos) continue;
        extra += std::string(line) + "\n";
    }
    return extra.empty() ? std::string() : sha256_hex(bytes(extra));
}

void preserve(const fs::path& old, const fs::path& fresh) {
    auto was = manifest(old), now = manifest(fresh);
    bool changed = false;
    if (auto p = was.get("mod", "priority")) {
        now.set("mod", "priority", *p);
        changed = true;
    }
    if (auto s = was.find("shader.parameters")) {
        for (auto& [key, value] : s->entries) {
            if (!now.get("shader.parameters", key)) throw FormatError("Shader settings changed. Back up the old mod first.");
            now.set("shader.parameters", key, value);
            changed = true;
        }
    }
    const auto incoming = mod_options(now);
    for (const auto& field : mod_options(was)) {
        if (field.at_default()) continue;
        auto match = std::find_if(incoming.begin(), incoming.end(), [&](const auto& f) { return f.name == field.name; });
        if (match == incoming.end() || match->kind != field.kind || !match->valid(field.value))
            throw FormatError("Update cannot preserve " + field.label + ". Reset it or back up your mod first.");
        const auto canonical = "settings." + field.name;
        now.set(option_id(canonical) && now.find(canonical) ? canonical : "setting." + field.name, "value", field.value);
        changed = true;
    }
    if (changed && !now.save(utf8(fresh / "mod.ini"))) throw FormatError("Cannot preserve mod settings.");
}

std::string launcher_title(std::string title) {
    std::string result;
    bool space = false;
    for (unsigned char c : title) {
        if (c < 128 && !std::isalnum(c) && !strchr("-_.()[]", c)) {
            space = true;
            continue;
        }
        if (result.empty() && c == '.') continue;
        if (space && !result.empty()) result += ' ';
        space = false;
        result += char(c);
    }
    // Match the launcher's 60-character cap, including multibyte UTF-8 names.
    size_t count = 0;
    for (size_t i = 0; i < result.size(); ++i) {
        if ((u8(result[i]) & 0xc0) != 0x80 && ++count > 60) {
            result.resize(i);
            break;
        }
    }
    while (!result.empty() && (result.back() == ' ' || result.back() == '.'))
        result.pop_back();
    return to_lower(result);
}
bool candidate(const std::string& folder, const Mod& mod) {
    auto title = launcher_title(mod.name);
    auto name = to_lower(folder);
    if (name == title || name == "gamebanana " + std::to_string(mod.id)) return true;
    if (!name.starts_with(title + " (") || !name.ends_with(')')) return false;
    auto suffix = name.substr(title.size() + 2, name.size() - title.size() - 3);
    return !suffix.empty() && suffix.find_first_not_of("0123456789") == suffix.npos;
}

Installed record(Job& job, const fs::path& file, const fs::path& mods, int game, int id) {
    Installed r;
    if (!present(file)) return r;
    auto v = Value::parse(small(file));
    if (v["game"].integer() != game || v["submission"].integer() != id || v["source"].string() != "GameBanana" ||
        !v["paths"].is_object() || !v["paths"].size())
        throw FormatError("Invalid GameBanana install record.");
    r.file = v["file"].integer();
    r.added = v["added"].integer();
    r.version = v["version"].string();
    bool any = false;
    for (auto& [name, hash] : v["paths"].members()) {
        if (name.empty() || mod_id_from(name) != name || hash.string().size() != 64)
            throw FormatError("Invalid recorded destination.");
        r.paths.emplace(name, hash.string());
        if (present(mods / name)) {
            any = true;
            const auto content = fingerprint(job, mods / name);
            const auto extra = extra_text(mods / name);
            if (content != hash.string() || (!extra.empty() && extra != v["extra"][name].string()))
                r.conflict = "Local edits in mods/" + name;
        } else
            r.conflict = "Part of this mod was removed.";
    }
    if (!any) {
        fs::remove(file);
        return {};
    }
    return r;
}

void save(const fs::path& file, const Preview& p, const Installed& r) {
    Value v = Value::empty_object(), folders = Value::empty_object(), extra = Value::empty_object();
    for (auto& [name, hash] : r.paths) {
        folders.set(name, Value::of_string(hash));
        auto notes = extra_text(path(p.staging) / "unpacked" / name);
        if (!notes.empty()) extra.set(name, Value::of_string(notes));
    }
    v.set("extra", std::move(extra));
    v.set("game", Value::of_number(p.mod.game));
    v.set("submission", Value::of_number(p.mod.id));
    v.set("source", Value::of_string("GameBanana"));
    v.set("url", Value::of_string(p.mod.page()));
    v.set("file", Value::of_number(r.file));
    v.set("archive", Value::of_string(p.file.name));
    v.set("added", Value::of_number(r.added));
    v.set("version", Value::of_string(r.version));
    v.set("paths", std::move(folders));
    if (!write_host_file(utf8(file), bytes(v.dump()))) throw FormatError("Cannot write install record.");
}
} // namespace

Sources sources(const std::string& data, int game) {
    Sources result;
    const auto dir = path(data) / "gamebanana" / std::to_string(game);
    std::error_code ec;
    if (!fs::is_directory(fs::symlink_status(dir, ec))) return {};
    for (fs::directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
        try {
            const auto& file = it->path();
            if (file.extension() != ".json") continue;
            auto v = Value::parse(small(file));
            Source source{v["submission"].integer(), v["file"].integer()};
            if (!source || v["game"].integer() != game || v["source"].string() != "GameBanana" ||
                file.filename() != std::to_string(source.submission) + ".json" || !v["paths"].is_object()) continue;
            for (const auto& [name, hash] : v["paths"].members()) {
                if (name.empty() || name != mod_id_from(name) || hash.string().size() != 64) continue;
                auto [entry, fresh] = result.emplace(name, source);
                if (!fresh) entry->second = {}; // ambiguous ownership
            }
        } catch (const std::exception&) {
            // An unreadable receipt should never interfere with ordinary player transfers.
        }
    }
    return result;
}

Inventory inventory(Job& job, const std::string& data, int game, const std::vector<Mod>& catalog) {
    auto mods = path(data) / "mods", dir = records(data, game);
    directory(mods);
    Inventory result;
    std::vector<std::string> folders;
    for (auto& item : fs::directory_iterator(mods)) {
        job.check();
        if (fs::is_directory(item.symlink_status())) folders.push_back(utf8(item.path().filename()));
    }
    for (auto& m : catalog) {
        job.check();
        if (m.game != game) continue;
        auto r = record(job, dir / (std::to_string(m.id) + ".json"), mods, game, m.id);
        for (const auto& folder : folders) {
            if (!r.paths.count(folder) && candidate(folder, m)) r.conflict = "Possible external install in mods/" + folder;
        }
        if (r.file || !r.conflict.empty()) result[m.id] = std::move(r);
    }
    return result;
}

namespace {
std::mutex transaction;

void verify_installation(Job& job, const std::string& data, int game, const Mod& mod, const Installed& expected,
                         const std::string& folder) {
    auto current = inventory(job, data, game, {mod})[mod.id];
    if (!current.file || current.file != expected.file || current.paths != expected.paths || !current.paths.count(folder) ||
        !current.conflict.empty() || !expected.conflict.empty())
        throw FormatError("Installation changed. Check the folder in Mods.");
}

} // namespace

ModSettings read_settings(Job& job, const std::string& data, int game, const Mod& mod, const Installed& expected,
                          const std::string& folder) {
    std::lock_guard lock(transaction);
    verify_installation(job, data, game, mod, expected, folder);
    return read_mod_settings(data + "mods", folder);
}
void save_settings(Job& job, const std::string& data, int game, const Mod& mod, const Installed& expected,
                   const std::string& folder, const ModSettings& edit) {
    std::lock_guard lock(transaction);
    verify_installation(job, data, game, mod, expected, folder);
    save_mod_settings(data + "mods", folder, edit, job.cancel);
}

Preview::~Preview() {
    std::error_code ec;
    if (!staging.empty()) fs::remove_all(path(staging), ec);
}

static std::shared_ptr<Preview> unpack(Job& job, Client& client, const std::string& data, int game, Source source,
                                       const FileInfo* selection) {
    job.check();
    auto p = std::make_shared<Preview>();
    auto cache = path(platform::cache_dir(data));
    if (cache != path(data)) directory(cache.parent_path());
    cache /= "gamebanana-downloads-" + std::to_string(game);
    directory(cache);
    // An interrupted transfer may leave a partial ZIP. Never sweep a transaction
    // that could hold the player's previous version.
    for (const auto& entry : fs::directory_iterator(cache)) {
        job.check();
        // Cancelling a preview removes its directory on a background thread.
        // Skip vanished entries and leave any incomplete inspection alone.
        std::error_code ec;
        if (!utf8(entry.path().filename()).starts_with("gb-") || !fs::is_directory(entry.symlink_status(ec))) continue;
        const auto modified = entry.last_write_time(ec);
        if (ec || fs::file_time_type::clock::now() - modified < std::chrono::hours(24)) continue;
        bool backup = false;
        for (fs::directory_iterator it(entry.path(), ec), end; !ec && it != end; it.increment(ec)) {
            if (utf8(it->path().filename()).starts_with("old-")) {
                backup = true;
                break;
            }
        }
        if (!ec && !backup) fs::remove_all(entry.path(), ec);
    }
    auto temp = cache / ("gb-" + std::to_string(game) + "-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(temp)) throw FormatError("Cannot create download folder.");
    p->staging = utf8(temp);
    auto archive = temp / "download.zip";
    std::ofstream stream(archive, std::ios::binary);
    if (!stream) throw FormatError("Cannot create download.");
    p->mod = client.download(job, game, source, selection, [&](ByteSpan b) {
        return bool(stream.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size())));
    });
    stream.close();
    if (!stream) throw FormatError("Cannot finish download.");
    for (const auto& current : p->mod.files)
        if (current.id == source.file && current.blocked.empty()) {
            p->file = current;
            break;
        }
    const auto& name = p->file.name;
    const auto stem = mod_id_from(name.substr(0, name.size() - 4));
    if (stem.empty()) throw FormatError("Missing archive name.");
    std::string error;
    auto zip = ZipArchive::open(utf8(archive), &error);
    if (!zip) throw FormatError(error);
    validate(*zip);
    auto unpacked = temp / "unpacked";
    auto plan = plan_mod_install(*zip, stem + ".zip", utf8(unpacked), &error);
    if (!plan || plan->mods.empty()) throw FormatError(error);
    if (plan->mods.size() > 32) throw FormatError("Too many mods in one ZIP.");
    job.progress.cancel = &job.cancel;
    if (!install_mod_archive(*zip, *plan, utf8(unpacked), utf8(temp / "extract"), &job.progress, &error))
        throw FormatError(error);
    job.check();
    if (!selection) {
        for (const auto& m : plan->mods) fingerprint(job, unpacked / m.id, true);
        return p;
    }
    auto mods = path(data) / "mods";
    p->before = inventory(job, data, game, {p->mod})[source.submission];
    p->conflict = p->before.conflict;
    if (p->before.file && p->before.paths.size() != plan->mods.size()) p->conflict = "Package layout changed.";
    for (auto& m : plan->mods) {
        auto dest = m.id;
        if (plan->mods.size() == 1 && p->before.paths.size() == 1) dest = p->before.paths.begin()->first;
        if (dest != m.id) fs::rename(unpacked / m.id, unpacked / dest);
        p->destinations.push_back(dest);
        const auto fresh = unpacked / dest;
        const auto hash = fingerprint(job, fresh, true);
        p->staged_hashes.emplace(dest, hash);
        if (p->before.file && !p->before.paths.count(dest)) p->conflict = "Package paths changed.";
        if (present(mods / dest) && !p->before.paths.count(dest)) p->conflict = "External folder mods/" + dest;
        if (auto conflict = external_conflict(job, mods, p->before, fresh, hash); !conflict.empty()) p->conflict = conflict;
        if (plan->mods.size() == 1 && p->file.version.empty() && p->mod.version.empty())
            p->file.version = m.version.substr(0, 64);
    }
    return p;
}

std::shared_ptr<Preview> prepare(Job& job, Client& client, const std::string& data, const Mod& mod, const FileInfo& file) {
    return unpack(job, client, data, mod.game, {mod.id, file.id}, &file);
}

std::shared_ptr<Preview> stage_package(Job& job, Client& client, const std::string& data, int game, Source source) {
    return unpack(job, client, data, game, source, nullptr);
}

Installed commit(Job& job, const std::string& data, Preview& p) {
    std::lock_guard lock(transaction);
    job.check();
    if (!p.conflict.empty()) throw FormatError(p.conflict);
    auto temp = path(p.staging), mods = path(data) / "mods";
    auto file = records(data, p.mod.game) / (std::to_string(p.mod.id) + ".json");
    auto current = inventory(job, data, p.mod.game, {p.mod})[p.mod.id];
    if (!current.conflict.empty() || current.file != p.before.file || current.paths != p.before.paths)
        throw FormatError("Mods changed. Review the download again.");
    if (!fs::is_directory(fs::symlink_status(temp)) || !fs::is_directory(fs::symlink_status(temp / "unpacked")))
        throw FormatError("Staging folder changed.");
    Installed next{p.file.id, p.file.added, p.file.version.empty() ? p.mod.version : p.file.version, {}, {}};
    if (!fs::create_directory(temp / "defaults")) throw FormatError("Unexpected staged defaults.");
    std::vector<std::unique_ptr<ModDefaultsChange>> defaults;
    for (auto& dest : p.destinations) {
        auto fresh = temp / "unpacked" / dest;
        if (fingerprint(job, fresh, true) != p.staged_hashes.at(dest)) throw FormatError("Staged files changed. Download again.");
        auto conflict = external_conflict(job, mods, current, fresh, p.staged_hashes.at(dest));
        if (!conflict.empty()) throw FormatError(conflict);
        auto original = package_mod_settings(utf8(temp / "unpacked"), dest);
        if (current.paths.count(dest))
            preserve(mods / dest, fresh);
        else if (present(mods / dest))
            throw FormatError("Destination is now occupied.");
        next.paths[dest] = fingerprint(job, fresh, true);
        auto installed = present(fresh / "mod.ini") ? small(fresh / "mod.ini") : "";
        defaults.push_back(std::make_unique<ModDefaultsChange>(utf8(mods), dest, utf8(temp / "defaults"), original, installed));
    }
    if (present(temp / "record")) throw FormatError("Unexpected staging file.");
    save(temp / "record", p, next);
    job.check();
    // Commit folders and receipt together. No cancellable work after this boundary.
    for (auto& change : defaults) change->apply();
    size_t moved = 0, saved = 0;
    try {
        for (auto& dest : p.destinations) {
            if (current.paths.count(dest)) fs::rename(mods / dest, temp / ("old-" + dest));
            ++saved;
            if (present(mods / dest)) throw FormatError("Destination is now occupied.");
            fs::rename(temp / "unpacked" / dest, mods / dest);
            ++moved;
        }
        if (!host_rename(utf8(temp / "record"), utf8(file))) throw FormatError("Cannot save install history.");
    } catch (...) {
        std::error_code ec;
        while (saved) {
            auto& dest = p.destinations[--saved];
            if (saved < moved) fs::rename(mods / dest, temp / "unpacked" / dest, ec);
            if (!ec && current.paths.count(dest)) fs::rename(temp / ("old-" + dest), mods / dest, ec);
            if (ec) {
                p.staging.clear();
                throw FormatError("Could not restore a backup. Keep " + utf8(temp));
            }
        }
        throw;
    }
    for (auto& change : defaults) change->commit();
    return next;
}
} // namespace gt3r::gb
