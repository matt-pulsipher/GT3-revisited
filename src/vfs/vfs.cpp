#include "vfs/vfs.h"
#include "vfs/mod_settings.h"
#include "formats/pcsx2_textures.h"

#include "base/config.h"
#include "base/file.h"
#include "overlay/overlay.h"
#include "base/log.h"
#include "base/texel_hash.h"
#include "disc/disc.h"
#include "formats/course/course_recipe.h"
#include "platform/ios_files.h"
#include "render/mod_shader_source.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <memory>
#include <new>
#include <set>
#include <utility>

namespace gt3r {

namespace {
constexpr const char* kCourseDirs[] = {"courses/", "courses/US/", "courses/UK/", "courses/EU/", "courses/JP/"};
}

namespace {
thread_local HostSources* host_sources = nullptr; // this thread's innermost HostSources::Scope's

thread_local int recipes_nested = 0; // the recipes this thread is building, each for the one before

HostSources::Hash hash_of(const std::optional<Bytes>& file) {
    return file ? HostSources::Hash(bytes_hash(*file)) : std::nullopt;
}
// Every mod file is read here: what is noted is the very bytes given.
std::optional<Bytes> read_source(const std::string& host) {
    std::optional<Bytes> file = read_host_file(host);
    if (host_sources) host_sources->add(host, hash_of(file));
    return file;
}
void add_host_sources(HostSources* to, const HostSources& from) {
    if (!to) return;
    for (const auto& [path, hash] : from.files) to->add(path, hash);
}
} // namespace

// (Read twice with a change between: both stay, and never pass as unchanged.)
void HostSources::add(const std::string& path, const Hash& hash) {
    std::pair<std::string, Hash> file(path, hash);
    if (std::find(files.begin(), files.end(), file) == files.end()) files.push_back(std::move(file));
}

bool HostSources::unchanged() const {
    try {
        return std::all_of(files.begin(), files.end(), [](const auto& f) { return hash_of(read_host_file(f.first)) == f.second; });
    } catch (const std::bad_alloc&) { // (no memory to read one: not known to be unchanged)
        return false;
    }
}

HostSources::Scope::Scope(HostSources& into) : into_(into), outer_(std::exchange(host_sources, &into)) {}

HostSources::Scope::~Scope() {
    host_sources = outer_;
    add_host_sources(outer_, into_);
}

std::string normalize_vfs_path(std::string_view path) {
    std::string out;
    out.reserve(path.size());
    for (char c : path) {
        if (c == '\\') c = '/';
        if (c == '/' && (out.empty() || out.back() == '/')) continue;
        out.push_back(c);
    }
    return out;
}

Vfs::Vfs(Volume* base) : base_(base) { new_state(); }

void Vfs::new_state() {
    static std::atomic<u64> last = 0;
    std::lock_guard lock(recipe_mutex_);
    recipes_built_.clear();
    state_ = ++last;
}

void Vfs::set_language(Language l) {
    if (language_ == l) return;
    language_ = l;
    new_state(); // (a recipe's base is the language's own file)
}

void Vfs::set_wheel_dirs(WheelDirs dirs) {
    wheel_dirs_ = std::move(dirs);
    rebuild_index();
}

void Vfs::set_course_recipes(CourseRecipes recipes) {
    course_recipes_ = std::move(recipes);
    rebuild_index();
}

namespace {

void collect_files(const std::string& root, const std::string& rel, std::vector<std::string>& out, int depth) {
    if (depth > 16) return;
    for (const auto& [name, dir] : host_dir_names(rel.empty() ? root : root + "/" + rel)) {
        std::string child = rel.empty() ? name : rel + "/" + name;
        if (dir)
            collect_files(root, child, out, depth + 1);
        else
            out.push_back(child);
    }
}

// mod.ini's [shader] passes (file names in shaders/, in the order drawn, separated by commas) and [shader.parameters]
// (name = number). True when it lists the passes: then only those are drawn.
bool read_mod_shaders(const IniDocument& ini, const std::string& root, ModInfo& mod) {
    if (const IniDocument::Section* params = ini.find("shader.parameters")) {
        for (const auto& [key, value] : params->entries) {
            const std::string name(trim(key));
            const std::string text(trim(value));
            char* end = nullptr;
            const float v = std::strtof(text.c_str(), &end);
            if (!render::mod_shader_param_name_ok(name) || end == text.c_str() || !std::isfinite(v)) {
                LOG_WARN("Mod %s: shader parameter '%s = %s' left out (a name of letters, digits and _, and a number)",
                         mod.id.c_str(), name.c_str(), text.c_str());
                continue;
            }
            if (mod.shader_params.size() == size_t(render::kModShaderMaxParams)) {
                LOG_WARN("Mod %s: more than %d shader parameters; '%s' left out", mod.id.c_str(), render::kModShaderMaxParams,
                         name.c_str());
                continue;
            }
            mod.shader_params.emplace_back(name, v);
        }
    }
    if (const auto* scales = ini.find("shader.scale")) {
        for (const auto& [key, value] : scales->entries) {
            const auto scale = trim(value);
            const int divisor = scale == "0.5" ? 2 : scale == "0.25" ? 4 : scale == "0.125" ? 8 : 1;
            if (divisor == 1 && scale != "1")
                LOG_WARN("Mod %s: unknown scale for %s, using full resolution", mod.id.c_str(), key.c_str());
            mod.shader_divisors[root + "/shaders/" + std::string(trim(key))] = divisor;
        }
    }
    std::optional<std::string> list = ini.get("shader", "passes");
    if (!list) return false;
    if (auto state = ini.get("shader", "state")) {
        const std::string name(trim(*state));
        if (!name.empty() && name.find_first_of("/\\:") == std::string::npos && name.find("..") == std::string::npos) {
            const std::string path = root + "/shaders/" + name;
            if (host_path_exists(path)) mod.shader_state = path;
            else LOG_WARN("Mod %s: state shader %s not found", mod.id.c_str(), path.c_str());
        }
    }
    for (const char* comment : {" ;", "\t;", " #", "\t#"}) // (a comment after the list)
        if (const size_t at = list->find(comment); at != std::string::npos) list->erase(at);
    for (std::string_view item : split(*list, ',')) {
        const std::string name(trim(item));
        if (name.empty()) continue;
        if (name.find("..") != std::string::npos || name.find(':') != std::string::npos || name[0] == '/' || name[0] == '\\') {
            LOG_WARN("Mod %s: shader pass '%s' left out (a file in shaders/)", mod.id.c_str(), name.c_str());
            continue;
        }
        const std::string path = root + "/shaders/" + name;
        if (!host_path_exists(path)) {
            LOG_WARN("Mod %s: shader pass %s not found", mod.id.c_str(), path.c_str());
            continue;
        }
        mod.shaders.push_back(path);
    }
    return true;
}

// Match declarations against files we already discover. No path from a condition is opened.
void read_options(const IniDocument& ini, ModInfo& mod) {
    // A valid extension has already parsed the very same declarations.
    std::vector<ModSetting> local;
    const bool shared = mod.overlay && mod.overlay->error.empty();
    if (!shared) local = mod_options(ini);
    const auto& fields = shared ? mod.overlay->settings : local;
    if (const auto* sounds = ini.find("sound_effects")) {
        for (const auto& [name, raw] : sounds->entries) {
            const std::string text(trim(std::string_view(raw).substr(0, raw.find_first_of(";#"))));
            char* end = nullptr;
            const float gain = std::strtof(text.c_str(), &end);
            if (name.empty() || text.empty() || end != text.data() + text.size() || !std::isfinite(gain) || gain < 0 || gain > 1) {
                LOG_WARN("Mod %s: invalid gain for %s (expected 0 to 1)", mod.id.c_str(), name.c_str());
                continue;
            }
            mod.sound_gains[name] = gain;
        }
    }
    for (const auto& f : fields) {
        if (!f.sound.empty()) mod.sound_gains[f.sound] = f.uniform() / 100.0f;
        mod.settings.emplace(f.name, f.value);
        if (!f.shader.empty()) mod.shader_params.emplace_back(f.shader, f.uniform());
    }
    if (const auto* rules = ini.find("settings.requires")) {
        for (const auto& [path, condition] : rules->entries) {
            auto expr = trim(std::string_view(condition).substr(0, condition.find_first_of(";#")));
            auto colon = expr.find(':');
            auto key = trim(expr.substr(0, colon));
            auto it = mod.settings.find(std::string(key));
            if (colon == expr.npos || it == mod.settings.end() || it->second != trim(expr.substr(colon + 1)))
                mod.excluded.insert(path);
        }
    }
}

// A mod's textures/ (keys and paths) and its PCSX2 pictures, once: a registered pack's from the listing its mod keeps
// when there is one (Pcsx2Relister lists the pack again), else from the pack, then kept in that listing.
void list_mod_textures(ModInfo& m) {
    if (m.textures_listed) return;
    m.textures = texture_pack::pictures_in(m.root + "/textures");
    if (auto listed = m.pcsx2_registered ? texture_pack::read_pcsx2_listing(m.root, m.pcsx2_folder) : std::nullopt) {
        m.pcsx2_pictures = std::move(*listed);
        m.pcsx2_from_listing = true;
    } else {
        m.pcsx2_pictures = texture_pack::pcsx2_pictures_in(m.pcsx2_folder);
        if (m.pcsx2_registered && !texture_pack::write_pcsx2_listing(m.root, m.pcsx2_folder, m.pcsx2_pictures))
            LOG_WARN("Could not save %s/%s", m.root.c_str(), texture_pack::kPcsx2ListingFile);
    }
    if (!m.excluded.empty()) {
        std::erase_if(m.textures, [&](const auto& entry) { return m.excludes(entry.second); });
        std::erase_if(m.pcsx2_pictures, [&](const auto& entry) { return m.excludes(entry.second); });
    }
    m.textures_listed = true;
}

} // namespace

bool mod_for_disc(const std::vector<std::string>& discs, std::string_view key, std::string_view serial) {
    const std::string k = to_lower(key), s = to_lower(serial), ss = to_lower(short_serial(serial));
    bool listed = false, any_listed = false;
    for (const std::string& d : discs) {
        std::string n = to_lower(trim(d));
        const bool exclude = !n.empty() && n[0] == '!';
        if (exclude) n = to_lower(trim(std::string_view(n).substr(1)));
        const bool match = n == k || (!s.empty() && (n == s || n == ss));
        if (exclude && match) return false;
        if (!exclude) any_listed = true, listed = listed || match;
    }
    return !any_listed || listed;
}

void Vfs::scan_mods(const std::string& mods_dir, const IniDocument* config) {
    apply_mods(discover_mods(mods_dir, config, disc_key(), base_ ? base_->serial() : std::string(), false));
}

void Vfs::apply_mods(std::vector<ModInfo> mods) {
    mods_ = std::move(mods);
    rebuild_index();
}

std::vector<ModInfo> Vfs::discover_mods(const std::string& mods_dir, const IniDocument* config,
                                        const std::string& key, const std::string& serial, bool all_textures) {
    std::vector<ModInfo> found;
    const std::string section = "mods." + key;
    for (const std::string& id : list_host_dir(mods_dir)) {
        std::string root = mods_dir + "/" + id;
        if (!host_is_directory(root)) continue;
        ModInfo mod;
        mod.id = id;
        mod.root = root;
        mod.name = mod.id;
        mod.pcsx2_folder = root + "/replacements";
        bool shader_list = false;
        if (auto ini = IniDocument::load(root + "/mod.ini")) {
            mod.name = ini->get("mod", "name").value_or(mod.id);
            mod.version = ini->get("mod", "version").value_or("");
            mod.author = ini->get("mod", "author").value_or("");
            mod.description = ini->get("mod", "description").value_or("");
            if (auto folder = ini->get("mod", "pcsx2_folder"); folder && !folder->empty()) {
                mod.pcsx2_registered = true;
                const auto slash = mods_dir.find_last_of("/\\");
                const auto parent = slash == std::string::npos ? std::string() : mods_dir.substr(0, slash + 1);
                if (platform::restore_folder_access(*ini, "mod", "pcsx2_folder", parent) && !ini->save(root + "/mod.ini"))
                    LOG_WARN("Could not save %s/mod.ini", root.c_str());
                folder = ini->get("mod", "pcsx2_folder");
                const std::string rel = ini->get("mod", "pcsx2_replacements").value_or("replacements");
                mod.pcsx2_folder = rel == "." ? *folder : *folder + "/" + rel;
            }
            mod.priority = std::atoi(ini->get("mod", "priority").value_or("0").c_str());
            if (ini->find("extension")) mod.overlay = std::make_shared<overlay::Manifest>(overlay::manifest(*ini));
            shader_list = read_mod_shaders(*ini, root, mod);
            try {
                read_options(*ini, mod);
            } catch (const FormatError& e) {
                LOG_WARN("Mod %s: %s", mod.id.c_str(), e.what());
                if (auto rules = ini->find("settings.requires"))
                    for (auto& entry : rules->entries) mod.excluded.insert(entry.first);
            }
            const std::string discs = ini->get("mod", "discs").value_or("");
            for (std::string_view d : split(discs, ','))
                if (!trim(d).empty()) mod.discs.emplace_back(trim(d));
        }
        mod.for_disc = mod_for_disc(mod.discs, key, serial);
        if (config) {
            std::optional<std::string> on = config->get(section, mod.id);
            if (!on) on = config->get("mods", mod.id);
            if (on) mod.enabled = to_lower(*on) != "off" && *on != "0";
        }
        std::vector<std::string> files;
        collect_files(root + "/files", "", files, 0);
        for (auto& f : files) mod.files.push_back(normalize_vfs_path(f));
        for (const std::string& name : list_host_dir(root + "/cars"))
            if (name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".ini") mod.cars.push_back(root + "/cars/" + name);
        for (const std::string& name : list_host_dir(root + "/makers"))
            if (name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".ini") mod.makers.push_back(root + "/makers/" + name);
        for (const std::string& name : list_host_dir(root + "/courses"))
            if (name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".ini") mod.courses.push_back(root + "/courses/" + name);
        for (const std::string& name : list_host_dir(root + "/events"))
            if (name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".ini") mod.events.push_back(root + "/events/" + name);
        for (const std::string& name : list_host_dir(root + "/liveries")) {
            const std::string path = root + "/liveries/" + name;
            if (name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".ini") mod.liveries.push_back(path);
            else if (host_is_directory(path) && host_path_exists(path + "/livery.ini")) mod.liveries.push_back(path + "/livery.ini");
        }
        std::sort(mod.liveries.begin(), mod.liveries.end());
        for (const std::string& name : list_host_dir(root + "/wheels"))
            if (name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".ini") mod.wheels.push_back(root + "/wheels/" + name);
        if (mod.shaders.empty() && !shader_list) // (every shaders/*.glsl by name)
            for (const std::string& name : list_host_dir(root + "/shaders"))
                if (name.size() > 5 && to_lower(name.substr(name.size() - 5)) == ".glsl") mod.shaders.push_back(root + "/shaders/" + name);
        if (!mod.excluded.empty()) {
            std::erase_if(mod.files, [&](const auto& f) { return mod.excluded.contains("files/" + f); });
            for (auto* list : {&mod.cars, &mod.makers, &mod.courses, &mod.events, &mod.liveries, &mod.wheels, &mod.shaders})
                std::erase_if(*list, [&](const auto& f) { return mod.excludes(f); });
        }
        if (all_textures || mod.active()) list_mod_textures(mod); // (one that is off: when it is turned on, or the mods page counts them)
        LOG_INFO("Mod '%s' (%s): %zu files, %zu cars, %zu events, %zu wheels, %s textures, %zu shader passes, priority %d, %s",
                 mod.name.c_str(), mod.id.c_str(), mod.files.size(), mod.cars.size(), mod.events.size(), mod.wheels.size(),
                 mod.textures_listed ? std::to_string(mod.texture_count()).c_str() : "unlisted", mod.shaders.size(), mod.priority,
                 !mod.for_disc ? "for other discs" : mod.enabled ? "enabled" : "disabled");
        found.push_back(std::move(mod));
    }
    // Stable order: priority, then id, so load order is deterministic.
    std::sort(found.begin(), found.end(), [](const ModInfo& a, const ModInfo& b) {
        return a.priority != b.priority ? a.priority < b.priority : a.id < b.id;
    });
    return found;
}

std::vector<render::ModShaderPass> Vfs::shader_passes() const {
    std::vector<render::ModShaderPass> out;
    for (const ModInfo& m : mods_) // (sorted by priority, then id)
        if (m.active() && !m.shaders.empty()) {
            if (!m.shader_state.empty()) out.push_back({m.name, m.shader_state, m.shader_params, 1, m.id, true});
            for (const std::string& path : m.shaders) {
                const auto scale = m.shader_divisors.find(path);
                out.push_back({m.name, path, m.shader_params, scale == m.shader_divisors.end() ? 1 : scale->second, m.id});
            }
        }
    return out;
}

void Vfs::set_mod_enabled(const std::string& id, bool enabled) {
    for (ModInfo& m : mods_)
        if (m.id == id) m.enabled = enabled;
    rebuild_index();
}

bool Vfs::set_pcsx2_pictures(const std::string& id, const std::string& folder,
                             std::vector<std::pair<std::string, std::string>> pictures) {
    for (ModInfo& m : mods_) {
        if (m.id != id || m.pcsx2_folder != folder) continue;
        m.pcsx2_from_listing = false;
        if (pictures == m.pcsx2_pictures) return false;
        m.pcsx2_pictures = std::move(pictures);
        if (!texture_pack::write_pcsx2_listing(m.root, folder, m.pcsx2_pictures))
            LOG_WARN("Could not save %s/%s", m.root.c_str(), texture_pack::kPcsx2ListingFile);
        rebuild_textures();
        return true;
    }
    return false;
}

void Vfs::list_textures() {
    for (ModInfo& m : mods_) list_mod_textures(m);
}

float Vfs::sound_gain(const std::string& name) const {
    const auto it = sound_gains_.find(name);
    return it == sound_gains_.end() ? 1.0f : it->second;
}

void Vfs::rebuild_index() {
    sound_gains_.clear();
    overrides_.clear();
    override_source_.clear();
    recipes_.clear();
    for (const ModInfo& m : mods_) { // ascending priority: later wins
        if (!m.active()) continue;
        for (const auto& [name, gain] : m.sound_gains) sound_gains_[name] = gain;
        for (const std::string& f : m.files) {
            overrides_[f] = m.root + "/files/" + f;
            override_source_[f] = m.id;
            recipes_.erase(f);
        }
        // Course recipes: served where a mod's course file would be (their own course file, if any, is read from
        // the mod's folder).
        for (const std::string& f : m.courses) {
            const std::optional<IniDocument> ini = course::load_course_ini(f);
            if (!ini || !course::is_course_recipe(*ini)) continue;
            std::string label = f.substr(f.find_last_of('/') + 1);
            label.resize(label.size() - 4);
            // A course of the disc stays the disc's (the database refuses the INI, saying so).
            if (base_ && !course_recipes_.paths &&
                std::any_of(std::begin(kCourseDirs), std::end(kCourseDirs), [&](const char* dir) { return base_->find(dir + label) != nullptr; }))
                continue;
            for (const std::string& p : course_recipes_.paths ? course_recipes_.paths(label) : std::vector{"courses/US/" + label}) {
                recipes_[p] = {f, m.root, label};
                override_source_[p] = m.id;
            }
        }
    }
    // Mod wheels: their rims as the disc keeps its wheels. A label the disc has stays the disc's (the
    // shop would list it twice); one two mods give is the higher priority's.
    wheels_.clear();
    rims_.clear();
    const std::string& race_dir = wheel_dirs_.race;
    for (const ModInfo& m : mods_) {
        if (!m.active()) continue;
        for (const std::string& f : m.wheels) {
            ModWheelDef d = load_mod_wheel(f, m.id, m.root);
            if (d.error.empty() && base_ && base_->find(race_dir + d.label))
                d.error = "label " + d.label + " is a wheel of the disc";
            for (const std::string* r : {&d.model, &d.menu, &d.race})
                if (const std::string w = disc_rim(*r); d.error.empty() && !w.empty() && !exists(race_dir + w))
                    d.error = "the disc has no wheel " + w;
            wheels_.push_back(std::move(d));
        }
    }
    for (size_t i = 0; i < wheels_.size(); ++i) {
        ModWheelDef& d = wheels_[i];
        if (!d.error.empty()) continue;
        for (size_t j = i + 1; j < wheels_.size(); ++j)
            if (wheels_[j].error.empty() && wheels_[j].label == d.label) {
                d.error = "label " + d.label + " is also " + wheels_[j].mod_id + "'s, which wins";
                break;
            }
        if (!d.error.empty()) continue;
        for (const std::string* dir : {&wheel_dirs_.race, &wheel_dirs_.menu}) {
            const bool race = dir == &wheel_dirs_.race;
            const std::string p = *dir + d.label, from = race ? d.race_file() : d.menu_file();
            override_source_[p] = d.mod_id;
            const std::string w = disc_rim(from);
            if (w.empty() && !d.shape.any()) {
                overrides_[p] = from;
                continue;
            }
            ModRim r;
            r.shape = d.shape;
            if (w.empty()) r.host = from;
            else r.vol = exists(*dir + w) ? *dir + w : race_dir + w; // (a rim with no menus' file: the races')
            rims_[p] = r;
        }
    }
    rebuild_textures();
    new_state();
}

void Vfs::rebuild_textures() {
    auto pack = std::make_shared<texture_pack::Pack>();
    // Descending priority: the first file of a name stays. Each picture carries its mod's place
    // in the load order, which decides between a native and a PCSX2 picture of one texture.
    for (auto m = mods_.rbegin(); m != mods_.rend(); ++m) {
        if (!m->active()) continue;
        list_mod_textures(*m); // (one turned on since the load)
        const size_t priority = size_t(m.base() - mods_.begin());
        for (const auto& [key, path] : m->textures) pack->add_file(key, path, m->id, priority);
        for (const auto& [name, path] : m->pcsx2_pictures) pack->add_pcsx2_file(name, path, m->id, priority);
    }
    textures_ = pack->size() ? std::move(pack) : nullptr;
}

bool Vfs::exists(const std::string& path) const {
    std::string p = normalize_vfs_path(path);
    return overrides_.count(p) || rims_.count(p) || recipes_.count(p) || (base_ && base_->find(p));
}

std::optional<Bytes> Vfs::read(const std::string& path) const {
    std::string p = normalize_vfs_path(path);
    if (p == kModCarsList) { // "<mod id>\t<host path>" per line, mods in ascending priority
        std::string text;
        for (const ModInfo& m : mods_)
            if (m.active()) {
                for (const std::string& f : m.makers) text += m.id + "\t" + f + "\n"; // makers first
                for (const std::string& f : m.cars) text += m.id + "\t" + f + "\n";
                for (const std::string& f : m.courses) text += m.id + "\t" + f + "\n";
                for (const std::string& f : m.events) text += m.id + "\t" + f + "\n";
            }
        return Bytes(text.begin(), text.end());
    }
    if (p == kModWheelsList) {
        std::string text;
        for (const ModWheelDef& d : wheels_) {
            std::string root;
            for (const ModInfo& m : mods_)
                if (m.id == d.mod_id) root = m.root;
            text += d.mod_id + "\t" + d.file + "\t" + root + "\t" + d.error + "\n";
        }
        return Bytes(text.begin(), text.end());
    }
    if (p == kProgramFile) return base_ ? base_->read_program() : std::nullopt;
    if (p == kRegionFile) {
        if (!base_) return std::nullopt;
        std::string key = base_->region_data().to_text();
        return Bytes(key.begin(), key.end());
    }
    if (p == kStateFile) {
        std::lock_guard lock(recipe_mutex_);
        const std::string text = std::to_string(state_);
        return Bytes(text.begin(), text.end());
    }
    if (p == kDiscKeyFile) {
        if (!base_) return std::nullopt;
        std::string key = disc_key();
        return Bytes(key.begin(), key.end());
    }
    if (p == kLanguageFile) {
        if (!base_ && !language_) return std::nullopt;
        std::string code = text::language_code(language());
        return Bytes(code.begin(), code.end());
    }
    if (auto it = recipes_.find(p); it != recipes_.end()) return read_recipe(p, it->second);
    if (auto it = overrides_.find(p); it != overrides_.end()) {
        return read_source(it->second);
    }
    if (auto it = rims_.find(p); it != rims_.end()) {
        std::optional<Bytes> rim = it->second.vol.empty() ? read_source(it->second.host) : read(it->second.vol);
        if (rim && it->second.shape.any()) rim = wrap_shaped_rim(*rim, it->second.shape);
        return rim;
    }
    if (base_)
        if (const Volume::Entry* e = base_->find(p)) return base_->read(*e);
    return std::nullopt;
}

std::shared_ptr<const Bytes> Vfs::built_recipe(const std::string& path) const {
    const auto it = std::find_if(recipes_built_.begin(), recipes_built_.end(), [&](const BuiltRecipe& b) { return b.path == path; });
    if (it == recipes_built_.end()) return nullptr;
    if (!it->sources->unchanged()) {
        recipes_built_.erase(it);
        return nullptr;
    }
    std::rotate(it, it + 1, recipes_built_.end());
    add_host_sources(host_sources, *recipes_built_.back().sources);
    return recipes_built_.back().bytes;
}

void Vfs::keep_recipe(std::string path, std::shared_ptr<const Bytes> bytes, const std::shared_ptr<const HostSources>& sources) const {
    std::erase_if(recipes_built_, [&](const BuiltRecipe& b) { return b.path == path; });
    recipes_built_.push_back({std::move(path), std::move(bytes), sources});
    size_t total = 0;
    for (const BuiltRecipe& b : recipes_built_) total += b.bytes->size();
    for (auto it = recipes_built_.begin(); total > kRecipeBytes && it != recipes_built_.end();) {
        if (it->sources == sources) { // (this build's own)
            ++it;
            continue;
        }
        total -= it->bytes->size();
        it = recipes_built_.erase(it);
    }
}

std::optional<Bytes> Vfs::read_recipe(const std::string& path, ModRecipe recipe) const {
    u64 state = 0;
    {
        std::unique_lock lock(recipe_mutex_);
        std::shared_ptr<const Bytes> built = built_recipe(path);
        // Another thread building this recipe may give this file too. A thread building one itself does not wait: two
        // recipes that name each other would wait for each other.
        while (!built && !recipes_nested && std::find(recipes_building_.begin(), recipes_building_.end(), recipe.ini) != recipes_building_.end()) {
            recipe_done_.wait(lock);
            built = built_recipe(path);
        }
        if (built) {
            lock.unlock();
            return *built;
        }
        recipes_building_.push_back(recipe.ini);
        state = state_;
    }
    // At the build's end, whatever comes of it, the reads waiting go on.
    struct Building {
        const Vfs& vfs;
        const std::string& ini;
        Building(const Vfs& v, const std::string& i) : vfs(v), ini(i) { ++recipes_nested; }
        ~Building() {
            --recipes_nested;
            {
                std::lock_guard lock(vfs.recipe_mutex_);
                vfs.recipes_building_.erase(std::find(vfs.recipes_building_.begin(), vfs.recipes_building_.end(), ini));
            }
            vfs.recipe_done_.notify_all();
        }
    } building(*this, recipe.ini);
    const auto sources = std::make_shared<HostSources>();
    const HostSources::Scope scope(*sources);
    try {
        const std::optional<IniDocument> ini = load_recipe_ini(recipe.ini);
        if (!ini) throw FormatError("cannot read it");
        const auto reader = [this](const std::string& q) { return read(q); };
        CourseRecipes::Files files;
        if (course_recipes_.build_files) files = course_recipes_.build_files(*ini, recipe.label, path, recipe.root, reader);
        else files.emplace_back(path, course_recipes_.build ? course_recipes_.build(*ini, recipe.label, path, recipe.root, reader)
                                                            : build_mod_course_recipe(*ini, recipe.label, recipe.root, reader));
        if (files.empty()) throw FormatError("nothing was built");
        const auto built = std::make_shared<const Bytes>(std::move(files.front().second));
        if (std::lock_guard lock(recipe_mutex_); state == state_) {
            for (size_t i = 1; i < files.size(); ++i)
                keep_recipe(std::move(files[i].first), std::make_shared<const Bytes>(std::move(files[i].second)), sources);
            keep_recipe(path, built, sources);
        }
        return *built;
    } catch (const std::exception& e) {
        LOG_WARN("Course recipe %s: %s", recipe.ini.c_str(), e.what());
        return std::nullopt;
    }
}

void Vfs::race_loaded() const {
    std::lock_guard lock(recipe_mutex_);
    if (recipes_built_.size() > 1) recipes_built_.erase(recipes_built_.begin(), recipes_built_.end() - 1);
}

std::optional<Vfs::Stream> Vfs::open_stream(const std::string& path) const {
    std::string p = normalize_vfs_path(path);
    if (auto it = overrides_.find(p); it != overrides_.end()) {
        std::shared_ptr<File> file = File::open(it->second);
        if (!file) return std::nullopt;
        Stream s;
        s.size = file->size();
        s.read = [file](u64 off, void* out, size_t len) { file->read_at(off, out, len); };
        return s;
    }
    if (!base_) return std::nullopt;
    const Volume::Entry* e = base_->find(p);
    if (!e) return std::nullopt;
    Stream s;
    s.size = e->size;
    if (!e->compressed) {
        Volume* vol = base_;
        Volume::Entry entry = *e;
        s.read = [vol, entry, keep = weak_from_this().lock()](u64 off, void* out, size_t len) {
            vol->read_range(entry, off, out, len);
        };
    } else {
        auto data = std::make_shared<Bytes>(base_->read(*e));
        s.read = [data](u64 off, void* out, size_t len) {
            if (off > data->size() || data->size() - off < len) throw FormatError("stream read out of range");
            std::memcpy(out, data->data() + off, len);
        };
    }
    return s;
}

std::string Vfs::source_of(const std::string& path) const {
    std::string p = normalize_vfs_path(path);
    if (auto it = override_source_.find(p); it != override_source_.end()) return it->second;
    return base_ && base_->find(p) ? "disc" : "";
}

std::vector<std::string> Vfs::list_dir(const std::string& dir) const {
    std::string prefix = normalize_vfs_path(dir);
    if (!prefix.empty() && prefix.back() != '/') prefix += '/';
    std::vector<std::string> base_list = base_ ? base_->list_dir(prefix) : std::vector<std::string>{};
    std::set<std::string> dirs, files;
    for (auto& n : base_list) (n.back() == '/' ? dirs : files).insert(n);
    auto add = [&](const std::string& path) {
        std::string rest = path.substr(prefix.size());
        if (auto slash = rest.find('/'); slash != std::string::npos)
            dirs.insert(rest.substr(0, slash + 1));
        else
            files.insert(rest);
    };
    // (Every override, rim and recipe path has its mod in override_source_.)
    for (auto it = override_source_.lower_bound(prefix);
         it != override_source_.end() && it->first.compare(0, prefix.size(), prefix) == 0; ++it)
        add(it->first);
    std::vector<std::string> out(dirs.begin(), dirs.end());
    out.insert(out.end(), files.begin(), files.end());
    return out;
}

RegionData region_data(const std::function<std::optional<Bytes>(const std::string&)>& read) {
    if (std::optional<Bytes> b = read ? read(Vfs::kRegionFile) : std::nullopt)
        if (std::optional<RegionData> r = RegionData::from_text(std::string(b->begin(), b->end()))) return *r;
    return {};
}

Language language_of(const std::function<std::optional<Bytes>(const std::string&)>& read) {
    if (std::optional<Bytes> b = read ? read(Vfs::kLanguageFile) : std::nullopt)
        if (std::optional<Language> l = text::language_from_code(std::string(b->begin(), b->end()))) return *l;
    return region_data(read).default_language();
}

std::string disc_key_of(const std::function<std::optional<Bytes>(const std::string&)>& read) {
    if (std::optional<Bytes> b = read ? read(Vfs::kDiscKeyFile) : std::nullopt; b && !b->empty())
        return std::string(b->begin(), b->end());
    return region_key(region_data(read).region);
}

std::optional<Bytes> read_course_file(const std::function<std::optional<Bytes>(const std::string&)>& read, std::string_view label) {
    const std::string own = region_data(read).course_path(label, language_of(read));
    if (std::optional<Bytes> b = read(own)) return b;
    for (const char* dir : kCourseDirs)
        if (const std::string p = dir + std::string(label); p != own)
            if (std::optional<Bytes> b = read(p)) return b;
    return std::nullopt;
}

std::optional<Bytes> read_mod_folder_file(const std::string& root, std::string_view path) {
    const std::string p = normalize_vfs_path(path);
    if (p.empty() || p[0] == '/' || p.find(':') != std::string::npos || p == ".." || p.rfind("../", 0) == 0 ||
        p.find("/../") != std::string::npos || (p.size() >= 3 && p.compare(p.size() - 3, 3, "/..") == 0))
        throw FormatError("a path in the mod's folder, not " + std::string(path));
    return read_source(root + "/" + p);
}

std::optional<IniDocument> load_recipe_ini(const std::string& path) {
    const std::optional<Bytes> text = read_source(path);
    if (!text) return std::nullopt;
    return course::parse_course_ini(std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
}

Bytes build_mod_course_recipe(const IniDocument& ini, const std::string& label, const std::string& root,
                              const std::function<std::optional<Bytes>(const std::string&)>& read) {
    // Recipes may start from other mods' courses, recipes too, but not from each other in a loop: the labels being
    // built on this thread, the outermost first.
    thread_local std::vector<std::string> building;
    struct Nest {
        explicit Nest(const std::string& l) { building.push_back(l); }
        ~Nest() { building.pop_back(); }
    } nest(label);
    course::RecipeSources s;
    s.course = [&](const std::string& l) {
        if (std::find(building.begin(), building.end(), l) != building.end())
            throw FormatError("recipes name each other in a loop ('" + l + "' is being made)");
        return read_course_file(read, l);
    };
    s.file = [&](const std::string& path) { return read_mod_folder_file(root, path); };
    return course::build_course_recipe(ini, label, s);
}

std::string course_file_path(const Vfs& vfs, std::string_view label) {
    std::string own = vfs.region().course_path(label, vfs.language());
    if (vfs.exists(own)) return own;
    for (const char* dir : kCourseDirs) {
        std::string p = dir + std::string(label);
        if (vfs.exists(p)) return p;
    }
    return {};
}

} // namespace gt3r
