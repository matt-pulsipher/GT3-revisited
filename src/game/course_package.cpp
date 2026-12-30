#include "game/course_package.h"

#include "base/file.h"
#include "base/log.h"
#include "base/sha256.h"
#include "base/zstd.h"
#include "formats/course/course_recipe.h"
#include "formats/course/course_weather.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "vfs/mod_archive.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <filesystem>
#include <set>

namespace gt3r::game {

bool valid_course_label(std::string_view label) {
    return !label.empty() && label.size() <= 44 && !label.starts_with("L_") &&
           label.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") == std::string_view::npos;
}

namespace {

constexpr char kMagic[] = "GTCRS1";
constexpr size_t kMaxIni = 16u << 10, kMaxPng = 4u << 20, kMaxDrivers = 4u << 20;
constexpr u32 kPictureSize = 2048;

std::string course_path(const Vfs& vfs, const CourseFormat& format, const std::string& label) {
    return *format.folder ? format.folder + label : course_file_path(vfs, label);
}

std::string course_name(const IniDocument& ini, const std::string& label) {
    const std::string name = ini.get("course", "name").value_or("");
    return name.empty() ? label : name;
}

// Reject duplicate keys and unknown sections. The only paths in the installed INI are ones
// we assign below. In particular, there is no files/ tree to override another game file.
void check_definition(const IniDocument& ini, const CourseFormat& format) {
    if (!ini.find("course")) throw FormatError("missing [course]");
    for (const auto& s : ini.sections()) {
        if (s.name.empty() && s.entries.empty()) continue;
        const bool menu = format.menu_field && (s.name == "menu" || s.name == "pictures");
        if (!menu && s.name != "course" && s.name != "parts" && s.name != "conditions" && s.name != "weather")
            throw FormatError("unknown course section");
        std::set<std::string> seen;
        for (const auto& [key, value] : s.entries) {
            const auto field = format.menu_field ? format.menu_field(s.name, key) : CourseMenuField::Unknown;
            // Descriptions can be paragraphs. They still fit inside the 16 KiB definition.
            if ((value.size() > 192 && field != CourseMenuField::Description) ||
                std::any_of(value.begin(), value.end(), [](unsigned char c) { return c < 32; }) ||
                !seen.insert(key).second)
                throw FormatError("invalid or repeated course setting");
            if (menu && field == CourseMenuField::Unknown) throw FormatError("unknown course menu setting");
            if (s.name == "course" && field == CourseMenuField::Unknown && key != "base" && key != "name" &&
                key != "surface" && key != "icon" && key != "map" && key != "logo" && key != "picture" &&
                !(format.separate_drivers && key == "cars"))
                throw FormatError("unknown course setting");
            if (s.name == "parts" && (!valid_course_label(key) || s.entries.size() > 16)) throw FormatError("invalid course part");
        }
    }
    course::course_conditions(ini);
    course::course_weather(ini);
}

namespace fs = std::filesystem;
fs::path fs_path(const std::string& p) { return fs::path(std::u8string(p.begin(), p.end())); }

// Source names are local to the author. They may be deeper than the generated install
// paths (files/courses/US/<label>), but even links must stay inside this one mod.
Bytes read_local(const std::string& root, const std::string& path, size_t limit) {
    const auto canonical = [](const std::string& p) {
        std::error_code ec;
        auto resolved = fs::canonical(fs_path(p), ec);
        if (ec) throw FormatError("a course file is missing");
        return resolved;
    };
    const auto relative = canonical(path).lexically_relative(canonical(root));
    if (relative.empty() || *relative.begin() == "..") throw FormatError("course file outside the mod");
    const auto file = File::open(path);
    if (!file || !file->size()) throw FormatError("a course file is missing or empty");
    if (file->size() > limit) {
        const std::string cap = limit < (1u << 20) ? std::to_string(limit >> 10) + " KiB" : std::to_string(limit >> 20) + " MiB";
        throw FormatError("a course file exceeds " + cap);
    }
    return file->read_at(0, size_t(file->size()));
}

// Canonical picture payload for the wire package: width, height, and zstd-compressed RGBA
// pixels. Avoids encoding PNGs with system zlib (zlib vs zlib-ng produce different deflate
// streams for identical pixels, which would make hosts and clients disagree on the package hash).
Bytes pack_picture(const PngImage& p) {
    net::Writer w;
    w.u32_(p.width);
    w.u32_(p.height);
    const ByteSpan raw(reinterpret_cast<const u8*>(p.rgba.data()), p.rgba.size() * 4);
    const Bytes compressed = deflate_zstd(raw);
    w.bytes(compressed);
    if (w.data.size() > kMaxPng) throw FormatError("course picture exceeds 4 MiB");
    return std::move(w.data);
}

Bytes pack_picture(ByteSpan data) {
    const auto size = png_size(data);
    if (!size || size->first > kPictureSize || size->second > kPictureSize) throw FormatError("invalid course picture");
    return pack_picture(decode_png(data, kPictureSize));
}

Bytes unpack_picture(ByteSpan data) {
    net::Reader r(data);
    const u32 width = r.u32_(), height = r.u32_();
    if (!r.ok() || !width || !height || width > kPictureSize || height > kPictureSize || !r.remaining())
        throw FormatError("invalid course picture");
    const Bytes raw = inflate_zstd(r.bytes(r.remaining()), size_t(width) * height * 4);
    PngImage p{width, height, std::vector<u32>(size_t(width) * height)};
    std::copy(raw.begin(), raw.end(), reinterpret_cast<u8*>(p.rgba.data()));
    const Bytes canonical = pack_picture(p);
    if (!std::equal(data.begin(), data.end(), canonical.begin(), canonical.end()))
        throw FormatError("unexpected course picture data");
    return encode_png(p.width, p.height, p.rgba);
}

// Each file is length-prefixed, in the order its reference appears in the recipe. No archive
// paths or file counts to trust. A zero length is allowed only for a missing drivers' file.
ByteSpan field(net::Reader& r, size_t limit, bool optional = false) {
    const u32 n = r.u32_();
    if (!r.ok() || (!n && !optional) || n > limit || n > r.remaining()) throw FormatError("bad course file size");
    return r.bytes(n);
}

void check_package_size(size_t bytes) {
    if (bytes > net::kMaxPackage)
        throw FormatError("course package exceeds " + std::to_string(net::kMaxPackage >> 20) + " MiB");
}

void field(net::Writer& w, ByteSpan b, size_t limit) {
    check_package_size(w.data.size() + 4 + b.size());
    if (b.size() > limit) throw FormatError("bad course input size");
    w.u32_(u32(b.size()));
    w.bytes(b);
}

// The same walk maps the host's own sources to a portable recipe, and checks each reference
// against its assigned name on receipt. No file lookup on the receiver beyond this package.
ModPackage inputs(IniDocument& ini, const CourseFormat& format, const std::string& label,
                  const Vfs& vfs, const std::string& root, net::Reader* wire) {
    check_definition(ini, format);
    ModPackage p;
    p.label = label;
    size_t total = 0;
    auto add = [&](const std::string& path, Bytes data, size_t limit) {
        total += data.size();
        check_package_size(total);
        if (data.empty() || data.size() > limit) throw FormatError("bad course input size");
        p.files.push_back({path, std::move(data)});
    };
    const bool own = !ini.get("course", "base");
    if (own) {
        if (wire) throw FormatError("missing course base");
        ini.set("course", "base", "files/" + course_path(vfs, format, label));
    }
    for (auto& s : ini.sections()) {
        for (auto& [key, value] : s.entries) {
            const bool menu_art = format.menu_field && format.menu_field(s.name, key) == CourseMenuField::Picture;
            const bool art = menu_art || (s.name == "course" && (key == "icon" || key == "logo" || key == "map" || key == "picture"));
            if (!art && s.name != "parts" && !(s.name == "course" && key == "base") && !(s.name == "conditions" && key == "like")) continue;
            if (art && value.empty()) continue;
            if (!art && !course::recipe_value_is_file(value)) {
                if (!valid_course_label(value) || value == label) throw FormatError("invalid course reference");
                const std::string path = course_path(vfs, format, value);
                if (path.empty() || !vfs.base() || !vfs.base()->find(path) || vfs.source_of(path) != "disc")
                    throw FormatError("course source " + value + " is not on this disc");
                continue;
            }
            // A menu picture can override a fallback of the same name. Keep both.
            const std::string dest = "inputs/" + (menu_art ? s.name + "_" + key : key) + (art ? ".png" : ".crs");
            if (wire && value != dest) throw FormatError("unexpected course file reference");
            if (value.empty() || value.front() == '/' || value.front() == '\\' || value.find(':') != std::string::npos ||
                (menu_art && value.find("..") != std::string::npos))
                throw FormatError("unsafe course file reference");
            const std::string path = root + "/" + normalize_vfs_path(value);
            if (art) {
                if (wire) {
                    const ByteSpan bytes = field(*wire, kMaxPng);
                    add(dest, unpack_picture(bytes), kMaxPng);
                } else add(dest, pack_picture(read_local(root, path, kMaxPng)), kMaxPng);
            } else {
                const bool drivers = format.separate_drivers && (key == "base" || key == "road");
                const bool use_drivers = drivers && (key == "road" || !ini.get("parts", "road"));
                CourseInput input;
                if (wire) {
                    const ByteSpan bytes = field(*wire, net::kMaxPackage);
                    if (has_magic(bytes, "glTF")) throw FormatError("unexpected glTF course input");
                    input.course.assign(bytes.begin(), bytes.end());
                    if (drivers) {
                        const ByteSpan ad = field(*wire, kMaxDrivers, true);
                        if (!use_drivers && !ad.empty()) throw FormatError("unused course drivers");
                        input.drivers.assign(ad.begin(), ad.end());
                    }
                    format.prepare(input, key, vfs, label);
                    if (!std::equal(bytes.begin(), bytes.end(), input.course.begin(), input.course.end()))
                        throw FormatError("unexpected course part data");
                } else {
                    input.course = read_local(root, path, net::kMaxPackage);
                    if (use_drivers && host_path_exists(path + ".ad")) input.drivers = read_local(root, path + ".ad", kMaxDrivers);
                    format.prepare(input, key, vfs, label);
                }
                add(dest, std::move(input.course), net::kMaxPackage);
                if (use_drivers && !input.drivers.empty()) add(dest + ".ad", std::move(input.drivers), kMaxDrivers);
            }
            value = dest;
        }
    }
    const std::string text = ini.serialize();
    add("courses/" + label + ".ini", Bytes(text.begin(), text.end()), kMaxIni);
    return p;
}

std::string check(const ModPackage& p, const Vfs& vfs, const CourseFormat& format, const IniDocument& ini) {
    return format.check(vfs, p.label, ini, [&](const std::string& path) -> std::optional<Bytes> {
        for (const ModPackage::File& f : p.files)
            if (f.path == path) return f.data;
        return std::nullopt;
    });
}

} // namespace

CoursePackage build_course_package(const Vfs& vfs, const CourseFormat& format, const std::string& label) {
    if (!valid_course_label(label)) throw FormatError("invalid course label");
    const std::string source = vfs.source_of(course_path(vfs, format, label));
    std::string root, path;
    for (const ModInfo& m : vfs.mods())
        if (m.active())
            for (const std::string& file : m.courses) {
                if (file.substr(0, file.size() - 4) != m.root + "/courses/" + label) continue;
                if (!path.empty() || source != m.id) throw FormatError("conflicting course mods for " + label);
                root = m.root, path = file;
            }
    if (path.empty()) throw FormatError("no course mod for " + label);
    const Bytes definition = read_local(root, path, kMaxIni);
    IniDocument ini = course::parse_course_ini(std::string(definition.begin(), definition.end()));
    ModPackage p = inputs(ini, format, label, vfs, root, nullptr);
    const std::string digest = check(p, vfs, format, ini);
    if (digest != format.check(vfs, label, ini, {})) throw FormatError("the packaged road differs from the mounted course");
    net::Writer w;
    w.str(kMagic);
    w.str(label);
    w.str(digest);
    // Up to two empty drivers fields can follow the base and road. Avoid
    // growing an entire course-sized buffer just for those extra bytes.
    size_t size = w.data.size() + (format.separate_drivers ? 8 : 0);
    for (const auto& f : p.files) size += 4 + f.data.size();
    w.data.reserve(std::min<size_t>(size, net::kMaxPackage));
    field(w, p.files.back().data, kMaxIni);
    for (size_t i = 0; i + 1 < p.files.size(); ++i) {
        const auto& f = p.files[i];
        field(w, f.data, net::kMaxPackage);
        if (format.separate_drivers && (f.path == "inputs/base.crs" || f.path == "inputs/road.crs") &&
            p.files[i + 1].path != f.path + ".ad")
            field(w, {}, 0);
    }
    return {{sha256_hex(w.data), u32(w.data.size()), course_name(ini, label)}, std::move(w.data)};
}

ModPackage read_course_package(ByteSpan blob, const Vfs& vfs, const CourseFormat& format, const std::string& label,
                               const std::string& expected_name) {
    if (blob.size() > net::kMaxPackage || !valid_course_label(label)) throw FormatError("invalid course package");
    net::Reader r(blob);
    if (r.str() != kMagic || r.str() != label) throw FormatError("wrong course package");
    const std::string digest = r.str();
    const ByteSpan definition = field(r, kMaxIni);
    IniDocument ini = course::parse_course_ini(std::string(definition.begin(), definition.end()));
    if (!expected_name.empty() && course_name(ini, label) != expected_name) throw FormatError("the course name differs from the offer");
    ModPackage p = inputs(ini, format, label, vfs, {}, &r);
    const auto& normalized = p.files.back().data;
    if (!r.ok() || !r.at_end() || !std::equal(definition.begin(), definition.end(), normalized.begin(), normalized.end()))
        throw FormatError("unexpected course data");
    if (check(p, vfs, format, ini) != digest) throw FormatError("the road differs from the host's");
    return p;
}

std::string offer_course(net::Session& session, net::Settings& settings, const CourseLibrary& library) {
    settings.course_mod.reset();
    try {
        const auto kind = library.kind(settings.course);
        if (kind == CourseLibrary::Kind::Disc) return {};
        if (kind == CourseLibrary::Kind::Missing) return "Choose an available course";
        if (session.course() == settings.course && session.settings().course_mod) {
            settings.course_mod = session.settings().course_mod;
            return {};
        }
        CoursePackage pkg = build_course_package(library.vfs, library.format, settings.course);
        session.offer_package(pkg.offer.hash, std::move(pkg.blob));
        settings.course_mod = std::move(pkg.offer);
        return {};
    } catch (const std::exception& e) {
        return "Cannot share " + settings.course + " (" + e.what() + ")";
    }
}

void CourseDownload::accept(net::Session& session) {
    if (!prompting() || !session.settings().course_mod || prompt_ != session.settings().course_mod->hash) return;
    accepted_ = prompt_;
    prompt_.clear();
    session.request_package(accepted_, 0, session.settings().course_mod->size);
}

std::string CourseDownload::update(net::Session& session, const CourseLibrary& library) {
    prompt_.clear();
    if (!session.joined() || session.is_host() || !session.in_lobby() || session.course_ready()) {
        accepted_.clear();
        return {};
    }
    const net::CourseMod& mod = *session.settings().course_mod;
    const std::string& label = session.course();
    if (accepted_ != mod.hash) accepted_.clear();
    if (!valid_course_label(label)) return "invalid course label";
    std::string installed;
    try {
        const CourseLibrary::Kind kind = library.kind(label);
        if (kind == CourseLibrary::Kind::Disc) return "another course already uses " + label;
        if (kind == CourseLibrary::Kind::Missing) {
            if (mod.size > session.package_limit(0))
                return "Course exceeds the 32 MiB relay limit. Install it locally or connect directly.";
            if (accepted_.empty()) {
                prompt_ = mod.hash;
                return {};
            }
            const auto* d = session.download(mod.hash);
            if (!d || d->failed) return "the course download failed";
            if (!d->done) return {};
            auto blob = session.take_package(mod.hash);
            if (!blob || blob->size() != mod.size) return "incomplete course download";
            const ModPackage p = read_course_package(*blob, library.vfs, library.format, label, mod.name);
            blob.reset();
            const net::Player* host = session.player(0);
            // Reserve a fresh directory. A disabled download or a manually edited folder
            // must never be overwritten, including when a failed install is rolled back.
            const std::string id = "dl-" + mod.hash.substr(0, 12);
            std::error_code ec;
            if (!host_make_dir(library.mods_dir)) return "could not create the Mods folder";
            if (!fs::create_directory(fs_path(library.mods_dir) / id, ec))
                return ec ? "could not create the course folder" : "check the existing course in Mods before rejoining";
            installed = id;
            std::string error;
            const auto dir = install_mod_package(p, mod.hash, library.mods_dir, mod.name, host ? host->name : "Host", &error);
            if (!dir) throw FormatError("could not save the course (" + error + ")");
            library.rescan();
            if (library.kind(label) != CourseLibrary::Kind::Mod) throw FormatError("the course did not load");
        }
        // A label alone never proves a match. This also checks which files actually won
        // the mod priority order, both for a fresh install and for an existing course.
        if (build_course_package(library.vfs, library.format, label).offer != mod) {
            if (installed.empty()) return "your copy of " + label + " differs. Disable it in Mods and rejoin";
            throw FormatError("the installed course differs from the host's");
        }
        if (!installed.empty()) LOG_INFO("Online: installed course %s in %s", label.c_str(), installed.c_str());
        session.confirm_course(mod.hash);
        accepted_.clear();
        return {};
    } catch (const std::exception& e) {
        if (!installed.empty() && remove_mod_folder(library.mods_dir, installed)) {
            try {
                library.rescan();
            } catch (const std::exception& err) {
                LOG_WARN("Online: could not reload the mods: %s", err.what());
            }
        }
        return "cannot use " + label + " (" + e.what() + ")";
    }
}

} // namespace gt3r::game
