#include "game/mod_package.h"

#include "base/file.h"
#include "formats/model/gltf.h"
#include "formats/png_reader.h"
#include "formats/png_writer.h"
#include "game/data/car_database.h"
#include "game/data/mod_cars.h"
#include "game/package_file.h"
#include "net/protocol.h"
#include "vfs/vfs.h"

#include <SDL3/SDL_filesystem.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <set>

namespace gt3r::game {

namespace package_file {

std::string ext_of(const std::string& p) {
    size_t d = p.rfind('.');
    std::string e = d == std::string::npos ? "" : p.substr(d + 1);
    for (char& c : e) c = char(std::tolower(u8(c)));
    return e;
}

bool fail(std::string* error, const std::string& m) {
    if (error) *error = m;
    return false;
}

std::string relative_to(const std::string& root, const std::string& path) {
    std::string r = root, p = path;
    std::replace(r.begin(), r.end(), '\\', '/');
    std::replace(p.begin(), p.end(), '\\', '/');
    if (!r.empty() && r.back() != '/') r += '/';
    if (p.compare(0, r.size(), r) != 0) return {};
    return p.substr(r.size());
}

Bytes serialize(ModPackage p, const char (&magic)[8], bool (*definition)(const std::string& path)) {
    std::stable_sort(p.files.begin(), p.files.end(), [&](const ModPackage::File& a, const ModPackage::File& b) {
        const bool ai = definition(a.path), bi = definition(b.path);
        if (ai != bi) return ai;
        return a.path < b.path;
    });
    net::Writer w;
    w.data.reserve(p.serialized_size());
    w.bytes(ByteSpan(reinterpret_cast<const u8*>(magic), 8));
    w.str(p.label);
    w.u8_(u8(p.files.size()));
    for (const ModPackage::File& f : p.files) {
        w.str(f.path);
        w.u32_(u32(f.data.size()));
        w.bytes(f.data);
    }
    return std::move(w.data);
}

std::optional<ModPackage> parse(ByteSpan blob, const Format& fmt, std::string* error) {
    constexpr size_t kMaxPng = 4u << 20;
    auto bad = [&](const std::string& m) -> std::optional<ModPackage> {
        fail(error, "package: " + m);
        return std::nullopt;
    };
    if (blob.size() > kMaxPackageBytes) return bad("too large");
    if (blob.size() < 10 || std::memcmp(blob.data(), fmt.magic, 8) != 0) return bad(std::string("not a ") + fmt.kind + " package");
    net::Reader r(blob.subspan(8));
    ModPackage p;
    p.label = r.str();
    size_t n = r.u8_();
    if (fmt.valid_label && (!r.ok() || !fmt.valid_label(p.label))) return bad("bad label");
    if (!r.ok() || n == 0 || n > fmt.max_files) return bad("bad file count");
    const std::string definition = std::string(fmt.folder) + "/" + p.label + ".ini";
    std::set<std::string> seen;
    int inis = 0;
    for (size_t i = 0; i < n; ++i) {
        ModPackage::File f;
        f.path = r.str();
        u32 size = r.u32_();
        if (!r.ok() || size > r.remaining()) return bad("truncated");
        if (!safe_package_path(f.path)) return bad("unsafe path '" + f.path + "'");
        std::string lower = f.path;
        for (char& c : lower) c = char(std::tolower(u8(c)));
        if (!seen.insert(lower).second) return bad("duplicate path '" + f.path + "'");
        std::string e = ext_of(f.path);
        if (e == "ini") {
            if (f.path != definition) return bad("the definition must be " + definition);
            if (size > fmt.max_ini) return bad("definition too large");
            ++inis;
        } else if (e == "png") {
            if (size > kMaxPng) return bad(f.path + " is larger than 4 MB");
        } else if (e != "glb") { // the package limit bounds models, check_package_contents checks geometry and textures
            return bad("file type not allowed: " + f.path);
        }
        ByteSpan d = r.bytes(size);
        f.data.assign(d.begin(), d.end());
        p.files.push_back(std::move(f));
    }
    if (!r.at_end()) return bad("trailing data");
    if (inis != 1) return bad(std::string("exactly one ") + fmt.kind + " definition expected");
    return p;
}

} // namespace package_file

using namespace package_file;

namespace {

constexpr char kMagic[8] = {'G', 'T', '3', 'P', 'K', 'G', '1', 0};
constexpr size_t kMaxIni = 64u << 10;
constexpr u32 kMaxImageDim = 2048;
constexpr size_t kMaxVertices = 500000;

// Why `data` is no picture a package may hold (a PNG of at most 2048 x 2048 that decodes); empty when it is one.
std::string png_problem(ByteSpan data) {
    if (const auto sz = png_size(data); !sz || sz->first > kMaxImageDim || sz->second > kMaxImageDim)
        return "not a PNG of at most 2048 x 2048";
    try {
        decode_png(data, kMaxImageDim);
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

std::string lower(std::string s) {
    for (char& c : s) c = char(std::tolower(u8(c)));
    return s;
}

// A value a downloaded definition may set (unset = the donor's, always fine).
template <class T>
bool in_range(const std::optional<T>& v, double lo, double hi) {
    return !v || (std::isfinite(double(*v)) && double(*v) >= lo && double(*v) <= hi);
}

} // namespace

bool safe_package_path(const std::string& path) {
    if (path.empty() || path.size() > 96) return false;
    int levels = 0;
    size_t start = 0;
    for (;;) {
        size_t slash = path.find('/', start);
        std::string part = path.substr(start, slash == std::string::npos ? std::string::npos : slash - start);
        if (part.empty() || part[0] == '.' || part.size() > 48) return false; // no "", ".", "..", hidden names
        for (char c : part)
            if (!std::isalnum(u8(c)) && c != '.' && c != '_' && c != '-') return false;
        if (++levels > 3) return false;
        if (slash == std::string::npos) break;
        start = slash + 1;
    }
    return true;
}

size_t ModPackage::serialized_size() const {
    size_t n = sizeof kMagic + 1 + label.size() + 1;
    for (const File& f : files) n += 1 + f.path.size() + 4 + f.data.size();
    return n;
}

bool ModPackage::add_file(const std::string& path, const std::string& source, std::string* error) {
    const auto file = gt3r::File::open(source);
    if (!file) return fail(error, "cannot read " + source);
    const size_t used = serialized_size() + 1 + path.size() + 4;
    if (used > kMaxPackageBytes || file->size() > kMaxPackageBytes - used)
        return fail(error, "package exceeds " + std::to_string(kMaxPackageBytes >> 20) + " MiB");
    try {
        files.push_back({path, file->read_at(0, size_t(file->size()))});
    } catch (const FormatError& e) {
        return fail(error, e.what());
    }
    return true;
}

std::optional<Bytes> build_mod_package(const data::CarDatabase& db, const Vfs& vfs, const std::string& label,
                                       std::string* error) {
    const data::ModCar* m = db.mod_car(label);
    if (!m) {
        fail(error, label + " is not a mod car");
        return std::nullopt;
    }
    if (m->exported) { // (its files are a disc's: never sent to another player)
        fail(error, label + " was exported from a disc: players who want it export it from their own");
        return std::nullopt;
    }
    std::string root;
    for (const ModInfo& mi : vfs.mods())
        if (mi.id == m->mod) root = mi.root;
    if (root.empty()) {
        fail(error, "the mod of " + label + " is not installed");
        return std::nullopt;
    }
    ModPackage p;
    p.label = label;
    auto add = [&](const std::string& host_path) -> bool {
        if (host_path.empty()) return true;
        std::string rel = relative_to(root, host_path);
        if (rel.empty() || !safe_package_path(rel)) return fail(error, host_path + " is outside the mod folder or has an unusual name");
        for (const ModPackage::File& f : p.files)
            if (f.path == rel) return true;
        return p.add_file(rel, host_path, error);
    };
    // What the definition names, by key, for the messages: a package holds each path once whatever its capitals, so two
    // names that differ only in them cannot both travel.
    std::vector<std::pair<std::string, const std::string*>> named = {
        {"the definition", &m->file},     {"[dealer] picture", &m->picture}, {"[dealer] thumb", &m->thumb},
        {"[dealer] logo", &m->logo},      {"[model] tire", &m->tire},        {"[model] tire_front", &m->tire_front},
        {"[model] tire_rear", &m->tire_rear}};
    for (const std::string& body : m->model_files) named.push_back({"its body", &body});
    for (size_t i = 0; i < named.size(); ++i)
        for (size_t j = 0; j < i; ++j) {
            const std::string &a = *named[i].second, &b = *named[j].second;
            if (a.empty() || b.empty() || a == b || lower(relative_to(root, a)) != lower(relative_to(root, b))) continue;
            fail(error, named[j].first + " " + relative_to(root, b) + " and " + named[i].first + " " + relative_to(root, a) +
                            " differ only in capitals: write them the same way");
            return std::nullopt;
        }
    for (const auto& [key, host_path] : named) {
        if (!add(*host_path)) return std::nullopt;
        // A tire picture this game cannot draw would make the others refuse the car: say which one, and why.
        if (key.starts_with("[model] tire") && !host_path->empty()) {
            const std::string rel = relative_to(root, *host_path);
            const auto it = std::find_if(p.files.begin(), p.files.end(), [&](const ModPackage::File& f) { return f.path == rel; });
            const std::string why = png_problem(it == p.files.end() ? ByteSpan{} : ByteSpan(it->data));
            if (!why.empty()) {
                fail(error, key + " " + relative_to(root, *host_path) + ": " + why);
                return std::nullopt;
            }
        }
    }
    return serialize_mod_package(std::move(p));
}

Bytes serialize_mod_package(ModPackage p) {
    return serialize(std::move(p), kMagic, [](const std::string& path) { return path.rfind("cars/", 0) == 0 && ext_of(path) == "ini"; });
}

std::optional<ModPackage> parse_mod_package(ByteSpan blob, std::string* error) {
    return parse(blob, {kMagic, "car", "cars", kMaxPackageFiles, kMaxIni, nullptr}, error);
}

bool validate_mod_package(const ModPackage& p, const data::CarDatabase& db, const std::string& expected_label,
                          std::string* error) {
    if (p.label != expected_label) return fail(error, "package is for " + p.label + ", not " + expected_label);
    const ModPackage::File* ini = nullptr;
    for (const ModPackage::File& f : p.files)
        if (ext_of(f.path) == "ini") ini = &f;
    if (!ini) return fail(error, "no car definition");
    std::string err;
    std::optional<data::ModCarDef> def =
        data::parse_mod_car(std::string_view(reinterpret_cast<const char*>(ini->data.data()), ini->data.size()), &err);
    if (!def) return fail(error, "definition: " + err);
    if (def->label != p.label) return fail(error, "definition names " + def->label + ", not " + p.label);
    if (!db.car(def->donor)) return fail(error, "its donor car " + def->donor + " is not on this disc");
    // Plausible values only (a definition can be hand-written; these bound what physics sees).
    struct Range {
        bool ok;
        const char* what;
    };
    const Range ranges[] = {
        {in_range(def->weight_kg, 300, 5000), "weight"},
        {in_range(def->length_mm, 2000, 7000) && in_range(def->width_mm, 1200, 2700) && in_range(def->height_mm, 800, 2600),
         "dimensions"},
        {in_range(def->wheelbase_mm, 1500, 4500) && in_range(def->front_track_mm, 1000, 2400) &&
             in_range(def->rear_track_mm, 1000, 2400),
         "wheelbase / track"},
        {in_range(def->front_weight_pct, 20, 80), "weight distribution"},
        {in_range(def->cd, 0.1, 1.5) && in_range(def->frontal_area_m2, 0.8, 6.0), "aerodynamics"},
        {in_range(def->ride_height_mm, 30, 400), "ride height"},
        {in_range(def->power_kw, 1, 1500) && in_range(def->torque_nm, 1, 3000) && in_range(def->rated_kw, 1, 1500),
         "power / torque"},
        {in_range(def->max_rpm, 1000, 25000) && in_range(def->idle_rpm, 0, 3000) && in_range(def->base_rpm, 0, 25000),
         "engine speed"},
        {in_range(def->regen_kw, 0, 1000) && in_range(def->regen_torque_nm, 0, 3000) && in_range(def->regen_g, 0, 1.5),
         "regeneration"},
        {in_range(def->motor_inertia, 0, 10), "motor inertia"},
        {in_range(def->output_pct, 50, 200), "output factor"},
        {in_range(def->front_torque_pct, 0, 100), "torque split"},
        {in_range(def->final_drive, 1, 15) && in_range(def->reverse, 0.5, 8), "final drive"},
        {in_range(def->grip_pct, 50, 150), "tyre grip"},
        {in_range(def->whine_order, 0, 200) && in_range(def->whine_level, 0, 4) && in_range(def->inverter_level, 0, 4),
         "motor sound"},
        {def->pokes.size() <= 64, "raw values"},
        {std::abs(def->model_lower_mm) <= 500, "body offset"},
    };
    for (const Range& r : ranges)
        if (!r.ok) return fail(error, std::string("implausible ") + r.what);
    for (float g : def->gears) // electric single-speed reductions run up to ~15:1
        if (!(g >= 0.2f && g <= 20.0f)) return fail(error, "implausible gear ratio");
    for (const auto& [rpm, nm] : def->curve)
        if (!(rpm >= 0 && rpm <= 25000 && nm >= 0 && nm <= 3000)) return fail(error, "implausible torque curve");
    // The files it references are exactly the package's other files.
    // (Bodies: the ones its scenes draw, at most one per scene, as build_mod_package packs them;
    // a key every scene overrides names nothing.)
    std::set<std::string> refs;
    for (const std::string& b : data::model_files_of(*def))
        if (!safe_package_path(b)) return fail(error, "unsafe reference '" + b + "'");
    const std::array<std::string, data::kCarScenes> bodies = data::resolve_model_files(*def);
    // (An unused [model] tire, beside both axles' own, travels not: data::tire_used.)
    static const std::string none;
    const std::string& tire = data::tire_used(*def) ? def->tire : none;
    std::vector<const std::string*> named = {&def->picture, &def->thumb, &def->logo, &tire, &def->tire_front, &def->tire_rear};
    for (const std::string& b : bodies) named.push_back(&b);
    std::set<std::string> lowered;
    for (const std::string* s : named)
        if (!s->empty()) {
            if (!safe_package_path(*s)) return fail(error, "unsafe reference '" + *s + "'");
            if (refs.insert(*s).second && !lowered.insert(lower(*s)).second)
                return fail(error, "the definition names " + *s + " twice in different capitals");
        }
    std::set<std::string> others;
    for (const ModPackage::File& f : p.files)
        if (&f != ini) others.insert(f.path);
    if (refs != others) return fail(error, "the package's files do not match what the definition references");
    for (const std::string& b : bodies)
        if (!b.empty() && ext_of(b) != "glb") return fail(error, "the body must be a .glb file");
    for (const std::string* s : std::initializer_list<const std::string*>{&def->picture, &def->thumb, &def->logo, &tire, &def->tire_front, &def->tire_rear})
        if (!s->empty() && ext_of(*s) != "png") return fail(error, "pictures must be .png files");
    return check_package_contents(p, error);
}

bool check_package_contents(const ModPackage& p, std::string* error) {
    for (const ModPackage::File& f : p.files) {
        std::string e = ext_of(f.path);
        try {
            if (e == "png") {
                if (const std::string why = png_problem(f.data); !why.empty()) return fail(error, f.path + ": " + why);
            } else if (e == "glb") {
                GlbOptions o;
                o.max_texture_dim = kMaxImageDim;
                o.reflections = false;
                scene::Model m = load_glb(f.data, o, f.path);
                size_t verts = 0;
                for (const scene::Mesh& mesh : m.meshes) verts += mesh.vertices.size();
                if (verts > kMaxVertices) return fail(error, f.path + ": more than 500,000 vertices");
            }
        } catch (const std::exception& ex) {
            return fail(error, f.path + ": " + ex.what());
        }
    }
    return true;
}

std::optional<std::string> install_mod_package(const ModPackage& p, const std::string& hash, const std::string& mods_dir,
                                               const std::string& car_name, const std::string& from, std::string* error) {
    if (hash.size() < 12) {
        fail(error, "bad package hash");
        return std::nullopt;
    }
    std::string dir = mods_dir;
    if (!dir.empty() && dir.back() != '/') dir += '/';
    dir += "dl-" + hash.substr(0, 12);
    auto clean = [](std::string s) {
        for (char& c : s)
            if (c == '\n' || c == '\r' || c == '[' || c == ']' || c == '=') c = ' ';
        return s;
    };
    std::string ini = "[mod]\nname = " + clean(car_name) + " (downloaded)\nauthor = " + clean(from) +
                      "\ndescription = Downloaded from an online battle. Package " + hash +
                      "\npriority = -100\n";
    if (!SDL_CreateDirectory(dir.c_str())) {
        fail(error, "cannot create " + dir);
        return std::nullopt;
    }
    for (const ModPackage::File& f : p.files) {
        if (!safe_package_path(f.path)) { // parse_mod_package checked this; never write outside the folder
            fail(error, "unsafe path");
            return std::nullopt;
        }
        std::string path = dir + "/" + f.path;
        std::string parent = path.substr(0, path.find_last_of('/'));
        SDL_CreateDirectory(parent.c_str());
        // Pictures and bodies as our own encoding, never the sender's bytes: whatever else opens the files (a file
        // manager's thumbnails, the system's media scan) reads only what our encoders wrote.
        Bytes ours;
        try {
            if (ext_of(f.path) == "png") {
                const PngImage img = decode_png(f.data, kMaxImageDim);
                ours = encode_png(img.width, img.height, img.rgba);
            } else if (ext_of(f.path) == "glb") {
                ours = reencode_glb_images(f.data, kMaxImageDim);
            }
        } catch (const std::exception& ex) {
            fail(error, f.path + ": " + ex.what());
            return std::nullopt;
        }
        if (!write_host_file(path, ours.empty() ? ByteSpan(f.data) : ByteSpan(ours))) {
            fail(error, "cannot write " + path);
            return std::nullopt;
        }
    }
    if (!write_host_file(dir + "/mod.ini", ByteSpan(reinterpret_cast<const u8*>(ini.data()), ini.size()))) {
        fail(error, "cannot write mod.ini");
        return std::nullopt;
    }
    return dir;
}

} // namespace gt3r::game
