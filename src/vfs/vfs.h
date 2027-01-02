#pragma once

#include "disc/volume.h"
#include "formats/texture_pack.h"
#include "vfs/mod_wheels.h"

#include <array>
#include <condition_variable>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <vector>

namespace gt3r {

class IniDocument;
namespace overlay { struct Manifest; }
namespace render {
struct ModShaderPass;
}

// A mod is a directory under <user data>/mods/<id>/ containing:
//   mod.ini   [mod] name, version, author, description, priority, discs
//   files/    files mirroring GT3.VOL paths; each overrides or adds a file
//   cars/     new car definitions (*.ini, see game/data/mod_cars.h)
//   courses/  new courses (*.ini: name and surface; the course file itself is in files/courses/US/, or the INI is a
//             recipe (formats/course/course_recipe.h) whose course file is served at courses/US/<label>)
//   events/   GT Mode events (*.ini, see game/data/mod_events.h)
//   textures/ replacement textures (PNGs named by key, formats/texture_pack.h)
//   liveries/ custom paint colours (*.ini or <name>/livery.ini, race/custom_paints.h)
//   wheels/   rims of their own (*.ini, vfs/mod_wheels.h): served where the disc keeps its rims
//             (Vfs::WheelDirs; GT3: wheel/<label>, menu/wheel/<label>)
// See docs/MODDING.md.
struct ModInfo {
    std::string id; // directory name
    std::string name;
    std::string version;
    std::string author;
    std::string description;
    int priority = 0; // higher wins
    std::shared_ptr<const overlay::Manifest> overlay; // [extension] in mod.ini, independent of data file activation
    bool enabled = true; // the player's choice for this disc ([mods.<disc key>], else [mods])
    // mod.ini's discs: the discs the mod is for (disc keys or serials: "eu, SCEF-50294"), and those it is not
    // for ("!eu"); empty: every disc.
    std::vector<std::string> discs;
    bool for_disc = true; // the open disc is one of `discs`
    bool active() const { return enabled && for_disc; }
    size_t texture_count() const { return textures.size() + pcsx2_pictures.size(); }
    // textures/ and the PCSX2 pictures looked through: at load for an active mod; for the others when one is turned on, or
    // when a screen counts them (Vfs::list_textures). A pack of tens of thousands of pictures that is off is not listed
    // at every start.
    bool textures_listed = false;
    std::string root; // absolute path to the mod directory
    std::vector<std::string> files; // VOL-relative paths provided
    std::vector<std::string> cars;  // host paths of cars/*.ini (game/data/mod_cars.h)
    std::vector<std::string> makers; // host paths of makers/*.ini
    std::vector<std::string> courses; // host paths of courses/*.ini (CarDatabase::load_mod_course_file)
    std::vector<std::string> events; // host paths of events/*.ini (game/data/mod_events.h)
    std::vector<std::string> liveries; // host paths of liveries/*.ini and liveries/*/livery.ini (race/custom_paints.h)
    std::string pcsx2_folder; // PCSX2 replacements: the registered pack's folder, or mods/<id>/replacements
    bool pcsx2_registered = false; // pcsx2_folder is a registered pack's (mod.ini's pcsx2_folder)
    std::vector<std::pair<std::string, std::string>> pcsx2_pictures; // their PCSX2 names and host paths
    // A registered pack (mod.ini's pcsx2_folder) whose pictures came from the listing its folder keeps
    // (texture_pack::kPcsx2ListingFile), not from the pack: it is to be listed again (vfs/pcsx2_relister.h).
    bool pcsx2_from_listing = false;
    std::vector<std::pair<u64, std::string>> textures; // textures/: key and host path of each picture
    std::vector<std::string> wheels; // host paths of wheels/*.ini (vfs/mod_wheels.h)
    // Shader mods (render/mod_shaders.h): host paths of its passes in shaders/, in the order drawn ([shader] passes, else
    // every shaders/*.glsl by name), and their parameters ([shader.parameters]: name = number, at most 16).
    std::vector<std::string> shaders;
    std::map<std::string, int> shader_divisors;
    std::string shader_state;
    std::vector<std::pair<std::string, float>> shader_params;
    std::map<std::string, float> sound_gains; // [sound_effects] and sound-bound sliders
    // Validated [setting.id] values, scoped to this mod. Conditions only filter discovered content.
    std::map<std::string, std::string> settings;
    std::set<std::string> excluded;
    bool excludes(const std::string& path) const {
        return !excluded.empty() && path.starts_with(root + "/") && excluded.contains(path.substr(root.size() + 1));
    }
};

// The host files something was made from, each with a hash of the bytes read then (nullopt: it could not be read): it
// need not be made again while reading them gives the same. unchanged() reads them to know, whatever their times say.
struct HostSources {
    using Hash = std::optional<std::array<u64, 2>>; // (base/texel_hash.h)
    std::vector<std::pair<std::string, Hash>> files;
    void add(const std::string& path, const Hash& hash);
    bool unchanged() const;

    // While it lives, `into` takes every mod file this thread reads through a Vfs, read_mod_folder_file or
    // load_recipe_ini. At its end they go to the Scope around it too: what is made there is made from them as well.
    class Scope {
    public:
        explicit Scope(HostSources& into);
        ~Scope();
        Scope(const Scope&) = delete;
        Scope& operator=(const Scope&) = delete;

    private:
        HostSources &into_, *outer_;
    };
};

// Layered read-only filesystem: enabled mods (by priority) over GT3.VOL.
// All engine asset loads go through here, so every asset is moddable.
// A Vfs held by a shared_ptr (the app's, which keeps its disc) lives as long as what may still read it on another
// thread: the readers made from it (menu::flow::vfs_reader), its disc streams and the Mods screen's texture export.
class Vfs : public std::enable_shared_from_this<Vfs> {
public:
    explicit Vfs(Volume* base);

    // Where the game's disc keeps its wheels' rims, as folder prefixes: the races' and the menus'.
    // Mod wheels' rims are served there (wheel/<label> on GT3), "disc:<wheel>" rims are read from
    // there, and a label found in `race` is a wheel of the disc. GT3 (the default): wheel/<w> and
    // menu/wheel/<w>; another game sets its own (Gran Turismo 4: wheel/lod/<w>, wheel/menu/<w>).
    struct WheelDirs {
        std::string race = "wheel/";
        std::string menu = "menu/wheel/";
    };
    const WheelDirs& wheel_dirs() const { return wheel_dirs_; }
    void set_wheel_dirs(WheelDirs dirs);

    // Where the mods' course recipes (formats/course/course_recipe.h) are served and how each of their files is built:
    // by default at courses/US/<label>, by build_mod_course_recipe. A game whose courses lie elsewhere, or come in more
    // than one file, sets its own before scan_mods.
    struct CourseRecipes {
        using Reader = std::function<std::optional<Bytes>(const std::string&)>;
        // The paths a recipe's course `label` is served at.
        std::function<std::vector<std::string>(const std::string& label)> paths;
        // The file at `path` (one of those) of the recipe `ini` for the mod course `label`; `root` is the mod's folder,
        // the game's files are read through `read`. Throws FormatError when it cannot be built.
        std::function<Bytes(const IniDocument& ini, const std::string& label, const std::string& path, const std::string& root,
                            const Reader& read)>
            build;
        // Optional, for a game whose courses come in more than one file: as `build`, the file at `path` first, then any
        // other of the label's files the same work gave, each with its path. The Vfs keeps those for their own reads.
        // Used in place of `build` when set.
        using Files = std::vector<std::pair<std::string, Bytes>>;
        std::function<Files(const IniDocument& ini, const std::string& label, const std::string& path, const std::string& root,
                            const Reader& read)>
            build_files;
    };
    void set_course_recipes(CourseRecipes recipes);

    // Scans `mods_dir` for mods; the player's choices come from `config`: [mods.<disc key>] for
    // this disc, else [mods] (the choices before discs had their own).
    void scan_mods(const std::string& mods_dir, const IniDocument* config);
    // Discover folders on a worker from a snapshot of the disc and config.
    // Only the main thread replaces the active index.
    static std::vector<ModInfo> discover_mods(const std::string& mods_dir, const IniDocument* config,
                                              const std::string& key, const std::string& serial, bool all_textures);
    void apply_mods(std::vector<ModInfo> mods);
    const std::vector<ModInfo>& mods() const { return mods_; }
    // The active mods' shader passes, in the order drawn: the mods from the lowest priority up, each mod's in its own order.
    std::vector<render::ModShaderPass> shader_passes() const;
    // Every mod's textures listed, the ones that are off too (a screen that shows their count).
    void list_textures();
    // Resolve when loading a bank, never in the mixer callback.
    float sound_gain(const std::string& name) const;
    void set_mod_enabled(const std::string& id, bool enabled);
    // A registered pack listed again (texture_pack::pcsx2_pictures_in(folder)): the pictures of the mod `id` while its
    // pack is still `folder`, kept in its folder's listing. True when they changed (textures() then has them).
    bool set_pcsx2_pictures(const std::string& id, const std::string& folder,
                            std::vector<std::pair<std::string, std::string>> pictures);

    bool exists(const std::string& path) const;
    std::optional<Bytes> read(const std::string& path) const;
    // A race is loaded: of the recipes' course files kept for its reads, only the one read last stays.
    void race_loaded() const;

    // Random-access stream over a file, for large assets (movies, music) that
    // should not be loaded whole. Disc entries stored uncompressed and mod
    // files are read in place; compressed disc entries are inflated once.
    struct Stream {
        u64 size = 0;
        std::function<void(u64 offset, void* out, size_t len)> read; // throws on error
    };
    std::optional<Stream> open_stream(const std::string& path) const;
    // "disc" or the providing mod's id; empty if missing.
    std::string source_of(const std::string& path) const;
    // The enabled mods' replacement textures, the higher priority's picture winning a key; null
    // when there are none.
    std::shared_ptr<const texture_pack::Pack> textures() const { return textures_; }
    // The enabled mods' wheels, as kModWheelsList lists them (errors included).
    const std::vector<ModWheelDef>& mod_wheels() const { return wheels_; }
    // Merged listing (mod-added files included). Dirs end with '/'.
    std::vector<std::string> list_dir(const std::string& dir) const;

    Volume* base() const { return base_; }
    // The disc's regional data set (NTSC-U when there is no disc).
    RegionData region() const { return base_ ? base_->region_data() : RegionData{}; }
    // Where the disc keeps its saves, replays and mod choices (DiscInfo::key; "us" when there is no disc).
    std::string disc_key() const { return base_ ? base_->disc_key() : region_key(Region::America); }
    // The config section of this disc's mod choices: "mods.<disc key>".
    std::string mods_section() const { return "mods." + disc_key(); }
    // The game's language (disc/region.h), which the app sets from its config; the region's
    // own (RegionData::default_language) until then.
    Language language() const { return language_ ? *language_ : region().default_language(); }
    void set_language(Language l);

    // Virtual file listing the enabled mods' definitions (makers, cars, courses, then events), one
    // "<mod id>\t<host path>" line each (ascending priority), so loaders that only get a reader
    // (game/data/mod_cars.h, mod_events.h) still see them.
    static constexpr const char* kModCarsList = "mods/.cars";
    // Virtual file listing the enabled mods' wheels (vfs/mod_wheels.h mod_wheels), one
    // "<mod id>\t<host path>\t<mod folder>\t<error>" line each (ascending priority); the error
    // is the Vfs's (a disc wheel's label, or one a higher priority mod also gives), else empty.
    static constexpr const char* kModWheelsList = "mods/.wheels";
    // Virtual file: the disc's packed program (CORE.GT3, Volume::read_program), for loaders
    // that read a reference table from it. Not moddable.
    static constexpr const char* kProgramFile = "disc/.core.gt3";
    // Virtual file: the disc's region key ("jp", "us", "eu"; region_key), for loaders that
    // only get a reader; a disc whose program names its own files (Gran Turismo Concept) adds
    // them on further lines (RegionData::to_text). Not moddable.
    static constexpr const char* kRegionFile = "disc/.region";
    // Virtual file: the game's language code ("US", "BR", ...; language()). Not moddable.
    static constexpr const char* kLanguageFile = "disc/.language";
    // Virtual file: a text that changes with the disc, the mods that are on and the language, and is no other Vfs's: with
    // HostSources, what a loader that only gets a reader can keep from one load to the next. Not moddable.
    static constexpr const char* kStateFile = "mods/.state";
    // Virtual file: the disc key (disc_key()). Not moddable.
    static constexpr const char* kDiscKeyFile = "disc/.key";

private:
    void rebuild_index();
    void rebuild_textures();
    Volume* base_;
    WheelDirs wheel_dirs_;
    std::optional<Language> language_;
    std::vector<ModInfo> mods_;
    std::map<std::string, float> sound_gains_;
    std::map<std::string, std::string> overrides_; // vol path -> host path
    std::map<std::string, std::string> override_source_; // vol path -> mod id
    std::shared_ptr<const texture_pack::Pack> textures_;
    std::vector<ModWheelDef> wheels_;
    // Mod wheels' rims that are not a file to read as it is (a disc rim, or one reshaped): vol path -> where it comes
    // from (a host path, else a vol path of the disc's) and its shape. Read wraps them (formats/model/wheel_model.h).
    struct ModRim {
        std::string host, vol;
        RimShape shape;
    };
    std::map<std::string, ModRim> rims_;
    // Mod courses built from a recipe: vol path (courses/US/<label>, or set_course_recipes's) -> its INI, its mod's
    // folder and its label.
    struct ModRecipe {
        std::string ini, root, label;
    };
    // A recipe's file as built. A race reads its course's files more than once, so they are kept while what they were
    // built from stays as it was: the last build's, and the ones read most recently up to kRecipeBytes in all.
    struct BuiltRecipe {
        std::string path;
        std::shared_ptr<const Bytes> bytes;
        std::shared_ptr<const HostSources> sources;
    };
    static constexpr size_t kRecipeBytes = 32u << 20;
    std::shared_ptr<const Bytes> built_recipe(const std::string& path) const; // null: to be built (recipe_mutex_ held)
    void keep_recipe(std::string path, std::shared_ptr<const Bytes> bytes, const std::shared_ptr<const HostSources>& sources) const; // (held too)
    std::optional<Bytes> read_recipe(const std::string& path, ModRecipe recipe) const;
    void new_state();
    CourseRecipes course_recipes_;
    std::map<std::string, ModRecipe> recipes_;
    mutable std::mutex recipe_mutex_;
    mutable std::condition_variable recipe_done_;
    mutable std::vector<BuiltRecipe> recipes_built_; // the last one read at the end
    mutable std::vector<std::string> recipes_building_; // the INIs being built, for reads on other threads to wait for
    u64 state_ = 0; // kStateFile's (recipe_mutex_): a recipe's file built before it changed is not kept
};

std::string normalize_vfs_path(std::string_view path);

// The data set of a reader's disc (its Vfs::kRegionFile); NTSC-U GT3 when it has none.
RegionData region_data(const std::function<std::optional<Bytes>(const std::string&)>& read);
// The game's language through a reader (Vfs::kLanguageFile), else the region's own.
Language language_of(const std::function<std::optional<Bytes>(const std::string&)>& read);
// The disc key through a reader (Vfs::kDiscKeyFile), else its region's key.
std::string disc_key_of(const std::function<std::optional<Bytes>(const std::string&)>& read);
// A mod.ini discs list names the disc (its key or serial, either way written; any case), and does
// not exclude it ("!SCES-50858": every disc but that one; an exported car's mod stays off on the
// disc it came from).
bool mod_for_disc(const std::vector<std::string>& discs, std::string_view key, std::string_view serial);

// A course file's path: the one the game reads (RegionData::course_path in the language),
// else another folder's that has it; "" when none does.
std::string course_file_path(const Vfs& vfs, std::string_view label);
// A course file by its label through a reader: the language's folder's (RegionData::course_path), else another
// folder's; nullopt when none has it.
std::optional<Bytes> read_course_file(const std::function<std::optional<Bytes>(const std::string&)>& read, std::string_view label);
// A file of a mod's folder `root` by its path from there ("parts/sky.glb"); nullopt when there is none. Throws
// FormatError on a path that leaves the folder (absolute, a drive, "..").
std::optional<Bytes> read_mod_folder_file(const std::string& root, std::string_view path);
// A recipe's INI, as course::load_course_ini.
std::optional<IniDocument> load_recipe_ini(const std::string& path);
// The course file of a mod course recipe (formats/course/course_recipe.h): its INI, its label, its mod's folder
// `root` (the mod's files: read from there), courses read through `read`. Throws FormatError when it cannot be built.
Bytes build_mod_course_recipe(const IniDocument& ini, const std::string& label, const std::string& root,
                              const std::function<std::optional<Bytes>(const std::string&)>& read);

} // namespace gt3r
