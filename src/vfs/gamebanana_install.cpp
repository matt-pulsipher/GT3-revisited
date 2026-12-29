#include "vfs/gamebanana_install.h"

#include "base/config.h"
#include "base/file.h"
#include "base/sha256.h"
#include "formats/json.h"
#include "platform/launcher.h"
#include "render/mod_shader_source.h"

#include <algorithm>
#include <cerrno>
#include <climits>
#include <cmath>
#include <cstdlib>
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

bool Setting::valid(std::string_view text) const {
    if (text.empty() || text.size() > 63 || text.find_first_not_of("0123456789+-.eE") != text.npos) return false;
    std::string token(text);
    char* end = nullptr;
    if (integer) {
        errno = 0;
        auto n = std::strtoll(token.c_str(), &end, 10);
        if (errno || n < INT_MIN || n > INT_MAX) return false;
    } else {
        if (!std::isfinite(std::strtof(token.c_str(), &end))) return false;
    }
    return end == token.data() + token.size();
}

namespace {
std::mutex transaction;

fs::path verified_manifest(Job& job, const std::string& data, int game, const Mod& mod, const Installed& expected,
                           const std::string& folder) {
    auto current = inventory(job, data, game, {mod})[mod.id];
    if (!current.file || current.file != expected.file || current.paths != expected.paths || !current.paths.count(folder) ||
        !current.conflict.empty() || !expected.conflict.empty())
        throw FormatError("Installation changed. Check the folder in Mods.");
    return path(data) / "mods" / path(folder) / "mod.ini";
}

// Track the spans of the numeric tokens so all other bytes survive a save.
struct Document {
    Settings settings;
    struct Span {
        size_t at, length;
    };
    std::vector<Span> spans;
    size_t priority_at = std::string::npos;

    explicit Document(const fs::path& file) {
        if (present(file)) settings.source = small(file);
        std::string_view text = settings.source ? std::string_view(*settings.source) : std::string_view{};
        settings.fields.push_back({"Priority", "0", {}, true});
        spans.push_back({text.npos, 0});
        std::string_view section;
        std::set<std::string_view> keys;
        for (auto raw : split(text, '\n')) {
            auto line = trim(raw);
            if (line.empty() || line.front() == '#' || line.front() == ';') continue;
            if (line.front() == '[') {
                auto close = line.find(']');
                if (close != line.npos) {
                    auto rest = trim(line.substr(close + 1));
                    if (rest.empty() || rest.front() == ';' || rest.front() == '#') {
                        section = trim(line.substr(1, close - 1));
                        if (section == "mod") priority_at = raw.data() - text.data() + raw.size();
                    }
                }
                continue;
            }
            auto eq = line.find('=');
            if (eq == line.npos) continue;
            auto key = trim(line.substr(0, eq));
            bool priority = section == "mod" && key == "priority";
            if (!priority && (section != "shader.parameters" || !render::mod_shader_param_name_ok(key))) continue;
            auto value = trim(line.substr(eq + 1));
            auto marker = value.find_first_of(";#");
            auto number = trim(value.substr(0, marker));
            Setting field{priority ? "Priority" : std::string(key), std::string(number),
                          marker == value.npos ? "" : std::string(trim(value.substr(marker + 1, 160))), priority};
            Span span{size_t(number.data() - text.data()), number.size()};
            if (priority) {
                if (spans[0].at != text.npos || !field.valid(number)) throw FormatError("Check the priority in mod.ini.");
                settings.fields[0] = field;
                spans[0] = span;
            } else if (field.valid(number) && settings.fields.size() <= render::kModShaderMaxParams) {
                if (!keys.insert(key).second) throw FormatError("Duplicate shader parameter in mod.ini.");
                settings.fields.push_back(field);
                spans.push_back(span);
            }
        }
    }
};
} // namespace

Settings read_settings(Job& job, const std::string& data, int game, const Mod& mod, const Installed& expected,
                       const std::string& folder) {
    std::lock_guard lock(transaction);
    return Document(verified_manifest(job, data, game, mod, expected, folder)).settings;
}
void save_settings(Job& job, const std::string& data, int game, const Mod& mod, const Installed& expected,
                   const std::string& folder, const Settings& edit) {
    std::lock_guard lock(transaction);
    auto file = verified_manifest(job, data, game, mod, expected, folder);
    Document doc(file);
    if (doc.settings.source != edit.source || doc.settings.fields.size() != edit.fields.size())
        throw FormatError("Settings changed on disk. Reopen Mod settings.");
    auto text = edit.source.value_or("");
    // Apply edits from the end so even a [mod] section after the shaders keeps its offsets.
    std::map<size_t, std::pair<size_t, std::string>, std::greater<>> changes;
    for (size_t i = 0; i < edit.fields.size(); ++i) {
        const auto& value = edit.fields[i].value;
        const auto& old = doc.settings.fields[i];
        if (value == old.value) continue;
        if (!old.valid(value)) throw FormatError("Invalid value for " + old.name);
        const auto span = doc.spans[i];
        if (span.at != text.npos)
            changes[span.at] = {span.length, value};
        else if (doc.priority_at != text.npos) {
            const bool crlf = doc.priority_at && text[doc.priority_at - 1] == '\r';
            changes[doc.priority_at] = {0, "\npriority = " + value + (crlf ? "\r" : "")};
        } else if (text.empty())
            changes[0] = {0, "[mod]\npriority = " + value + "\n"};
        else
            throw FormatError("Add a [mod] section before setting priority.");
    }
    if (changes.empty()) return;
    for (const auto& [at, change] : changes)
        text.replace(at, change.first, change.second);
    if (text.size() > 128 * 1024) throw FormatError("Settings are too large.");
    auto dir = records(data, game) / ("settings-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(dir)) throw FormatError("Cannot stage settings.");
    Preview cleanup;
    cleanup.staging = utf8(dir);
    auto temp = utf8(dir / "mod.ini");
    if (!write_host_file(temp, bytes(text))) throw FormatError("Cannot write settings.");
    job.check();
    if (!fs::is_directory(fs::symlink_status(file.parent_path())) || present(file) != edit.source.has_value() ||
        (edit.source && small(file) != *edit.source))
        throw FormatError("Settings changed on disk. Reopen Mod settings.");
    if (!host_rename(temp, utf8(file))) throw FormatError("Cannot replace mod.ini.");
}

Preview::~Preview() {
    std::error_code ec;
    if (!staging.empty()) fs::remove_all(path(staging), ec);
}

std::shared_ptr<Preview> prepare(Job& job, Client& client, const std::string& data, const Mod& mod, const FileInfo& file) {
    job.check();
    auto p = std::make_shared<Preview>();
    auto cache = path(platform::cache_dir(data));
    if (cache != path(data)) directory(cache.parent_path());
    cache /= "gamebanana-downloads-" + std::to_string(mod.game);
    directory(cache);
    // An interrupted transfer may leave a partial ZIP. Never sweep a transaction
    // that could hold the player's previous version.
    for (const auto& entry : fs::directory_iterator(cache)) {
        job.check();
        if (!fs::is_directory(entry.symlink_status()) || !utf8(entry.path().filename()).starts_with("gb-")) continue;
        if (fs::file_time_type::clock::now() - entry.last_write_time() < std::chrono::hours(24)) continue;
        bool backup = false;
        for (auto& f : fs::directory_iterator(entry.path()))
            if (utf8(f.path().filename()).starts_with("old-")) backup = true;
        std::error_code ec;
        if (!backup) fs::remove_all(entry.path(), ec);
    }
    auto temp = cache / ("gb-" + std::to_string(mod.game) + "-" + std::to_string(std::random_device{}()));
    if (!fs::create_directory(temp)) throw FormatError("Cannot create download folder.");
    p->staging = utf8(temp);
    if (!file.blocked.empty() || !safe_archive_path(file.name) || file.name.find('/') != file.name.npos ||
        !to_lower(file.name).ends_with(".zip"))
        throw FormatError("Invalid download name or scan.");
    std::string stem = mod_id_from(file.name.substr(0, file.name.size() - 4));
    if (stem.empty()) throw FormatError("Missing archive name.");
    auto archive = temp / (stem + ".zip");
    std::ofstream stream(archive, std::ios::binary);
    if (!stream) throw FormatError("Cannot create download.");
    p->mod = client.download(job, mod.id, file, [&](ByteSpan b) {
        return bool(stream.write(reinterpret_cast<const char*>(b.data()), std::streamsize(b.size())));
    });
    if (p->mod.game != mod.game) throw FormatError("Wrong game.");
    stream.close();
    if (!stream) throw FormatError("Cannot finish download.");
    for (auto& current : p->mod.files)
        if (current.id == file.id) p->file = current;
    std::string error;
    auto zip = ZipArchive::open(utf8(archive), &error);
    if (!zip) throw FormatError(error);
    validate(*zip);
    auto unpacked = temp / "unpacked";
    auto plan = plan_mod_install(*zip, utf8(archive.filename()), utf8(unpacked), &error);
    if (!plan || plan->mods.empty()) throw FormatError(error);
    if (plan->mods.size() > 32) throw FormatError("Too many mods in one ZIP.");
    job.progress.cancel = &job.cancel;
    if (!install_mod_archive(*zip, *plan, utf8(unpacked), utf8(temp / "extract"), &job.progress, &error))
        throw FormatError(error);
    job.check();
    auto mods = path(data) / "mods";
    p->before = inventory(job, data, mod.game, {p->mod})[mod.id];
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
    for (auto& dest : p.destinations) {
        auto fresh = temp / "unpacked" / dest;
        if (fingerprint(job, fresh, true) != p.staged_hashes.at(dest)) throw FormatError("Staged files changed. Download again.");
        auto conflict = external_conflict(job, mods, current, fresh, p.staged_hashes.at(dest));
        if (!conflict.empty()) throw FormatError(conflict);
        if (current.paths.count(dest))
            preserve(mods / dest, fresh);
        else if (present(mods / dest))
            throw FormatError("Destination is now occupied.");
        next.paths[dest] = fingerprint(job, fresh, true);
    }
    if (present(temp / "record")) throw FormatError("Unexpected staging file.");
    save(temp / "record", p, next);
    job.check();
    // Commit folders and receipt together. No cancellable work after this boundary.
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
    return next;
}
} // namespace gt3r::gb
