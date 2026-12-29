#include "game/data/car_database.h"

#include "base/config.h"
#include "base/file.h"
#include "base/log.h"
#include "game/data/mod_cars.h"
#include "game/data/mod_events.h"
#include "disc/volume.h"
#include "formats/course/course_file.h"
#include "formats/course/course_recipe.h"
#include "formats/model/car_model.h"
#include "formats/model/gtm1.h"
#include "formats/text/charset.h"
#include "track/track.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <new>
#include <unordered_set>

namespace gt3r::data {

namespace {

constexpr const char* kTableNames[] = {
    "brake",      "brake_controller", "steer",       "chassis",      "lightweight",  "racing_modify",
    "engine",     "port_polish",      "engine_balance", "displacement", "computer",   "na_tune",
    "turbine_kit", "drivetrain",      "flywheel",    "clutch",       "propeller_shaft", "gear",
    "suspension", "intercooler",      "muffler",     "lsd",          "tcsc",         "ascc",
    "wheel",      "tire_size",        "tire_force_vol", "tire_compound", "front_tire", "rear_tire",
    "car",        "car_variant",      "event",       "regulation",   "course",       "arcade_car",
};
static_assert(std::size(kTableNames) == size_t(TableId::Count));

// Tables whose records are purchasable parts with the common prefix.
bool is_part_table(TableId t) {
    int i = int(t);
    return i == 0 || i == 1 || i == 4 || (i >= 7 && i <= 21) || i == 28 || i == 29;
}

} // namespace

const char* table_name(TableId t) {
    size_t i = size_t(t);
    return i < std::size(kTableNames) ? kTableNames[i] : "?";
}

const char* drive_type_name(u8 t) {
    switch (t) {
    case 0: return "FR";
    case 1: return "FF";
    case 2: return "4WD";
    case 3: return "MR";
    case 4: return "RR";
    default: return "?";
    }
}

const std::array<int, 27> kCarPartTables = {
    0,  1,  2,  3,  4,  5,  6,  7,  8,  9,  10, 11, 12, 13, // br bc steer ch lw rm en pp eb ds co nt tk dt
    14, 15, 16, 21, 17, 18, 19, 20, 28, 29, 23, 22,         // fw cl ps ls ge su ic mu ft rt ascc tcsc
    24,                                                      // always 0 on disc; probably the wheel slot
};

u64 part_id(const Car& car, TableId table) {
    for (size_t i = 0; i < kCarPartTables.size(); ++i)
        if (kCarPartTables[i] == int(table)) return car.parts[i];
    return 0;
}

float Engine::curve_peak_ps() const {
    float best = 0;
    for (size_t i = 0; i < rpm.size() && i < torque.size(); ++i) best = std::max(best, torque[i] * rpm[i] / 716.2f);
    return best;
}

// 0x23AC80 (via 0x23ABF0 and 0x236A38; PAL 0x23BD00), a switch over the byte with the
// language tests 0x231680 (0), 0x231690 (1), 0x2316A0 (2) and 0x2316B0 (not 0 or 1); values
// over 8 offer the car. The NTSC-J program has no filter.
bool car_region_offered(u8 region_byte, Language lang) {
    const bool br = lang == Language::BR, us = lang == Language::US, jp = lang == Language::JP;
    const bool eu = is_european(lang);
    switch (region_byte) {
    case 1: return br;
    case 2: return !br;
    case 3: return us;
    case 4: return !us;
    case 5: return eu;
    case 6: return !eu;
    case 7: return jp;
    case 8: return !jp;
    default: return true;
    }
}

// The name 0x2343A0 and second string 0x234420 (also 0x23A050 / 0x23A0D8): language 0 the
// record's +0xF2 / +0xF4, language 2 +0x100 / +0x102, else +0xE4 / +0xE6.
CarNameFields car_name_fields(Language lang) {
    if (lang == Language::JP) return {0xF2, 0xF4};
    if (lang == Language::BR) return {0x100, 0x102};
    return {0xE4, 0xE6};
}

bool country_drives_on_left(std::string_view country) {
    return country == "jp" || country == "uk" || country == "aus";
}

DriverSide country_driver_side(std::string_view maker_country) {
    if (maker_country.empty()) return DriverSide::Unknown;
    return country_drives_on_left(maker_country) ? DriverSide::Right : DriverSide::Left;
}

bool CarDatabase::load(const Vfs& vfs, std::optional<std::string> suffix) {
    // The reader serves mods/.cars and the region file.
    return load([&](const std::string& p) { return vfs.read(p); }, std::move(suffix));
}

bool CarDatabase::load(const Volume& vol, std::optional<std::string> suffix) {
    return load(
        [&](const std::string& p) -> std::optional<Bytes> {
            const Volume::Entry* e = vol.find(p);
            if (!e) return std::nullopt;
            return vol.read(*e);
        },
        suffix ? std::move(suffix) : std::optional<std::string>(vol.region_data().db_suffix()));
}

bool CarDatabase::load(const Reader& read, std::optional<std::string> suffix_opt) {
    auto need = [&](const std::string& path) {
        auto b = read(path);
        if (!b) throw FormatError(path + " not found");
        return std::move(*b);
    };
    const std::string suffix = suffix_opt ? *suffix_opt : region_data(read).db_suffix();
    std::optional<Language> lang;
    if (std::optional<Bytes> b = read(Vfs::kLanguageFile)) lang = text::language_from_code(std::string(b->begin(), b->end()));
    // Without a language: the set's own for GT3's three sets, else (another game's set) the disc region's.
    language_ = lang.value_or(suffix == "_eu"   ? Language::BR
                              : suffix.empty()  ? Language::JP
                              : suffix == "_us" ? Language::US
                                                : region_data(read).default_language());
    extra_records_.clear();
    mod_cars_.clear();
    mod_tires_.reset();
    mod_makers_.clear();
    mod_courses_.clear();
    mod_events_.clear();
    mod_car_errors_.clear();
    mod_car_warnings_.clear();
    unsupported_ = false;
    paramdb_.clear();
    try {
        paramdb_ = need("database/paramdb" + suffix + ".db");
        Bytes str = need("database/paramstr" + suffix + ".db");
        Bytes uni = need("database/paramunistr" + suffix + ".db");
        paramstr_ = db::StringTable::parse(str);
        unistr_ = db::StringTable::parse(uni);
        // The id name index is a development aid (CORE.GT3 never loads it);
        // ids still work without it, only labels go missing.
        auto idx = read("database/.id_db_idx" + suffix + ".db");
        auto ids = read("database/.id_db_str" + suffix + ".db");
        if (idx && ids) names_.load(*idx, *ids);
        auto tables = db::parse_archive(paramdb_);
        if (tables.size() != size_t(TableId::Count))
            throw FormatError("paramdb: expected 36 tables, found " + std::to_string(tables.size()));
        // The archive's tables in the file's order, then each under the TableId it holds (table_layout).
        std::array<db::Table, size_t(TableId::Count)> parsed;
        for (size_t i = 0; i < tables.size(); ++i) parsed[i] = db::Table::parse(tables[i]);
        layout_ = table_layout(parsed);
        for (size_t i = 0; i < tables.size(); ++i) {
            const size_t t = size_t(layout_[i]);
            tables_[t] = std::move(parsed[i]);
            by_id_[t].clear();
            for (size_t r = 0; r < tables_[t].size(); ++r) by_id_[t].emplace(tables_[t].id_of(r), r);
        }
        if (layout_[size_t(TableId::Car)] != TableId::Car)
            LOG_INFO("CarDatabase: database/paramdb%s.db (table version 0x%04X) keeps its last six tables in another order", suffix.c_str(),
                     unsigned(tables_[0].version));
        // racemode.db labels (event race modes) are plain strings in the game.
        for (const char* m : {"RACE_MODE_SINGLE", "RACE_MODE_ENDULANCE", "RACE_MODE_LICENSE", "RACE_MODE_FREE_TIME_TRIAL",
                              "RACE_MODE_0_400", "RACE_MODE_0_1000", "RACE_MODE_TIME_ATTACK", "RACE_MODE_2P_BATTLE",
                              "RACE_MODE_MAX_SPEED_CHALLENGE", "RACE_MODE_DEMO", "RACE_MODE_TIME_TRIAL",
                              "RACE_MODE_FREE_PRACTICE", "RACE_MODE_REPLAY", "RACE_MODE_LOGGER"})
            names_.add(m);
        if (suffix == "_eu") us_medal_times(read);
        decode();
        // Mod cars (game/data/mod_cars.h), listed by the VFS: "<mod id>\t<host path>" lines. Their
        // texts become game text through the disc's JIS table (Japanese in a mod's names).
        if (auto list = read(Vfs::kModCarsList)) {
            text::JisTable jis;
            if (auto j = read("font/jis2uni.dat"); j && text::JisTable::is_utbl(*j)) {
                try {
                    jis = text::JisTable::parse(*j);
                } catch (const std::exception& e) {
                    LOG_WARN("CarDatabase: font/jis2uni.dat: %s", e.what());
                }
            }
            const text::JisTable* jp = jis.empty() ? nullptr : &jis;
            std::map<std::string, std::vector<std::string>> by_mod;
            std::vector<std::string> order;
            std::string text(list->begin(), list->end());
            for (std::string_view line : split(text, '\n')) {
                size_t tab = line.find('\t');
                if (tab == std::string_view::npos) continue;
                std::string mod(line.substr(0, tab));
                if (!by_mod.count(mod)) order.push_back(mod);
                by_mod[mod].emplace_back(line.substr(tab + 1));
            }
            std::vector<std::pair<std::string, std::vector<std::string>>> events; // after every mod's cars
            for (const std::string& mod : order) {
                std::vector<std::string> cars, evs;
                bool course_added = false;
                for (const std::string& f : by_mod[mod]) {
                    if (f.find("/makers/") != std::string::npos) load_mod_maker_file(*this, f, mod, jp);
                    else if (const size_t dir = f.find_last_of('/'); dir != std::string::npos && f.substr(0, dir).ends_with("/courses"))
                        course_added |= load_mod_course_file(f, read);
                    else if (f.find("/events/") != std::string::npos) evs.push_back(f);
                    else cars.push_back(f);
                }
                if (course_added) rebuild();
                load_mod_car_files(*this, cars, mod, jp);
                if (!evs.empty()) events.emplace_back(mod, std::move(evs));
            }
            settle_mod_car_makers(*this); // (a later mod's makers/*.ini may name a car's maker)
            for (const auto& [mod, files] : events) load_mod_event_files(*this, files, mod);
        }
    } catch (const std::exception& e) {
        error_ = e.what();
        unsupported_ = !paramdb_.empty() && dynamic_cast<const FormatError*>(&e) != nullptr; // there, but in no layout known here
        LOG_ERROR("CarDatabase: %s", error_.c_str());
        return false;
    }
    error_.clear();
    return true;
}

// Races run 60 steps a second on every disc, so on a PAL disc the licence tests' and the time attack's medal times (event
// +0x1C4 / +0x1C8 / +0x1CC: gold, silver, bronze) are the US release's, set for its 60 Hz runs: the PAL release retuned 39
// of them for its 50 Hz runs. The PAL disc carries the US database too (paramdb_us.db, the same file as the US disc's);
// only these three words are taken from it, every other field stays the PAL database's (docs/COMPATIBILITY.md).
void CarDatabase::us_medal_times(const Reader& read) {
    constexpr size_t kMedals = 0x1C4, kMedalsEnd = 0x1D0;
    const std::optional<Bytes> us = read("database/paramdb_us.db");
    if (!us) return; // no US copy: the disc's own times
    const std::vector<ByteSpan> tables = db::parse_archive(*us);
    if (tables.size() != size_t(TableId::Count)) return;
    const db::Table events = db::Table::parse(tables[size_t(TableId::Event)]);
    int n = 0;
    for (size_t i = 0; i < events.size(); ++i) {
        const ByteSpan* mine = record(TableId::Event, events.id_of(i));
        const ByteSpan theirs = events.records[i];
        if (!mine || mine->size() < kMedalsEnd || theirs.size() < kMedalsEnd ||
            std::equal(theirs.begin() + kMedals, theirs.begin() + kMedalsEnd, mine->begin() + kMedals))
            continue;
        Bytes r(mine->begin(), mine->end());
        std::copy(theirs.begin() + kMedals, theirs.begin() + kMedalsEnd, r.begin() + kMedals);
        put_record(TableId::Event, std::move(r));
        ++n;
    }
    LOG_INFO("CarDatabase: the US medal times for %d events (database/paramdb_us.db)", n);
}

size_t CarDatabase::place_of(TableId t) const {
    for (size_t i = 0; i < layout_.size(); ++i)
        if (layout_[i] == t) return i;
    return size_t(t);
}

const ByteSpan* CarDatabase::record(TableId t, u64 id) const {
    const auto& m = by_id_[size_t(t)];
    auto it = m.find(id);
    return it == m.end() ? nullptr : &tables_[size_t(t)].records[it->second];
}

void CarDatabase::put_record(TableId t, Bytes record) {
    db::Table& tab = tables_[size_t(t)];
    if (tab.record_size) record.resize(tab.record_size, 0);
    if (record.size() < 8) return;
    extra_records_.push_back(std::move(record));
    ByteSpan r = extra_records_.back();
    u64 id = rd64(r, 0);
    auto& index = by_id_[size_t(t)];
    if (auto it = index.find(id); it != index.end()) {
        tab.records[it->second] = r;
    } else {
        index.emplace(id, tab.records.size());
        tab.records.push_back(r);
    }
}

// A fresh cache for each database load, including failed reads. Car lists, paints and physics load the
// database too, so wait for a draw or the Mods screen before opening the PNGs.
struct CarDatabase::TirePictures {
    struct Picture {
        std::shared_ptr<const scene::Texture> texture;
        std::string problem;
    };
    std::mutex mutex;
    std::map<std::string, Picture> pictures;
    // host path -> (warning prefix, what is drawn instead), one per car and key
    std::map<std::string, std::vector<std::pair<std::string, std::string>>> pending;
    std::deque<Picture*> decoded;
    size_t bytes = 0;

    const Picture& load(const std::string& path) {
        Picture& p = pictures[path];
        if (p.texture || !p.problem.empty()) return p;
        try {
            const auto png = read_host_file(path);
            if (!png) throw FormatError("cannot read it");
            p.texture = std::make_shared<const scene::Texture>(tire_picture(*png));
        } catch (const std::exception& e) {
            p.problem = e.what();
            LOG_WARN("Mod car tire picture %s: %s; not drawn", path.c_str(), e.what()); // (mod_car_warnings says what is)
            return p;
        }
        // The Mods screen checks every file. Keep a bounded set of pictures, even for a folder full of
        // 2048 x 2048 PNGs (16 MiB each). Models already using an older one keep their copy of the texels.
        constexpr size_t kCacheBytes = 32u << 20;
        decoded.push_back(&p);
        bytes += p.texture->rgba.size() * sizeof(u32);
        while (bytes > kCacheBytes && decoded.size() > 1) {
            Picture& old = *decoded.front();
            decoded.pop_front();
            bytes -= old.texture->rgba.size() * sizeof(u32);
            old.texture.reset();
        }
        return p;
    }
};

std::shared_ptr<const scene::Texture> CarDatabase::mod_car_tire(const ModCar& car, int axle) const {
    const std::string& path = axle < 0 ? car.tire : axle == 0 ? car.tire_front : car.tire_rear;
    if (path.empty() || !mod_tires_) return {};
    std::lock_guard lock(mod_tires_->mutex);
    return mod_tires_->load(path).texture;
}

const std::vector<std::string>& CarDatabase::mod_car_warnings() const {
    if (!mod_tires_) return mod_car_warnings_;
    std::lock_guard lock(mod_tires_->mutex);
    for (const auto& [path, prefixes] : mod_tires_->pending) {
        const auto& p = mod_tires_->load(path);
        if (!p.texture)
            for (const auto& [prefix, instead] : prefixes) mod_car_warnings_.push_back(prefix + p.problem + "; " + instead);
    }
    mod_tires_->pending.clear();
    return mod_car_warnings_;
}

void CarDatabase::add_mod_car(ModCar m, const std::array<std::string, 3>& tire_names) {
    const std::pair<const char*, const std::string*> keys[3] = {{"tire", &m.tire}, {"tire_front", &m.tire_front}, {"tire_rear", &m.tire_rear}};
    for (size_t k = 0; k < 3; ++k) {
        const std::string& path = *keys[k].second;
        if (path.empty()) continue; // (an unused `tire` has no path: add_mod_car leaves it out)
        if (!mod_tires_) mod_tires_ = std::make_shared<TirePictures>();
        // What the tires it was for wear instead: an axle's own picture leaves that axle on `tire`'s when there is one,
        // and `tire` covers only the axles without their own.
        const bool front = k == 1 || (k == 0 && m.tire_front.empty()), rear = k == 2 || (k == 0 && m.tire_rear.empty());
        const char* instead = k > 0 && !m.tire.empty() ? "that axle's tires wear [model] tire"
                              : !rear ? "the donor's front tires are drawn"
                              : !front ? "the donor's rear tires are drawn" : "the donor's tires are drawn";
        mod_tires_->pending[path].push_back({m.file + ": [model] " + keys[k].first + " " + tire_names[k] + ": ", instead});
    }
    for (ModCar& x : mod_cars_)
        if (x.label == m.label) {
            x = std::move(m);
            return;
        }
    mod_cars_.push_back(std::move(m));
}

namespace {
// A mod course's recipe, tried as a race would load its course: what keeps it from being built, or its file from being
// raced on. A recipe with a course .glb takes long to build, and every screen that lists courses loads a database: the
// answer is kept while the recipe's files, the disc, the mods that are on and the language stay as they are.
struct RecipeCheck {
    std::string state; // Vfs::kStateFile
    HostSources sources;
    std::string not_built, not_raced; // empty: fine
};

// (Running out of memory is thrown: it says nothing about the file.)
std::string course_file_error(const Bytes& data, const std::string& id) {
    try {
        track::Track::from_course_file(data, id);
        const course::CourseFile cf = course::CourseFile::parse(data);
        const ByteSpan scenery = cf.section(data, course::kSlotScenery);
        if (scenery.empty() || !gtm1::Gtm1::is_gtm1(scenery)) throw FormatError("no GTM1 scenery");
        gtm1::Gtm1::parse(scenery);
    } catch (const std::bad_alloc&) {
        throw;
    } catch (const std::exception& e) {
        return e.what();
    }
    return {};
}

// (`file` is the recipe's INI, `ini` read from it, `sources` that read.)
RecipeCheck check_recipe(const std::string& file, const HostSources& sources, const IniDocument& ini, const std::string& id,
                         const std::string& root, const CarDatabase::Reader& read) {
    static std::mutex mutex;
    static std::map<std::string, RecipeCheck> checks; // by the INI's path
    const std::optional<Bytes> state = read(Vfs::kStateFile); // (none: not a Vfs's reader)
    RecipeCheck c;
    if (state) {
        c.state.assign(state->begin(), state->end());
        std::lock_guard lock(mutex);
        if (const auto it = checks.find(file); it != checks.end() && it->second.state == c.state && it->second.sources.unchanged()) return it->second;
    }
    c.sources = sources;
    try {
        const HostSources::Scope scope(c.sources);
        c.not_raced = course_file_error(build_mod_course_recipe(ini, id, root, read), id);
    } catch (const std::bad_alloc& e) { // (not kept: tried again next time)
        c.not_built = e.what();
        return c;
    } catch (const std::exception& e) {
        c.not_built = e.what();
    }
    if (state) {
        std::lock_guard lock(mutex);
        checks[file] = c;
    }
    return c;
}
} // namespace

bool CarDatabase::load_mod_course_file(const std::string& file, const Reader& read) {
    auto fail = [&](const std::string& why) {
        LOG_WARN("Mod course %s: %s", file.c_str(), why.c_str());
        add_mod_car_error(file + ": " + why);
        return false;
    };
    HostSources sources;
    const std::optional<IniDocument> ini = [&] {
        const HostSources::Scope scope(sources);
        return load_recipe_ini(file);
    }();
    if (!ini) return fail("cannot read");
    std::string id = file.substr(file.find_last_of('/') + 1);
    id.resize(id.size() - 4);
    const u64 key = db::id_hash(id);
    if (record(TableId::Course, key)) return fail("there is already a course '" + id + "'");
    const std::optional<std::string> own_surface = ini->get("course", "surface");
    const std::string surface = own_surface.value_or("tarmac");
    if (surface != "tarmac" && surface != "dirt") return fail("surface is tarmac or dirt, not '" + surface + "'");
    if (table(TableId::Course).records.empty()) return fail("this disc has no course table");
    if (id.starts_with("L_")) return fail("a label starting L_ is a license section's, which the course lists leave out");
    // The mod's folder (the parent of courses/): its pictures and a recipe's files are relative to it.
    const std::string root = file.substr(0, file.find_last_of('/', file.find_last_of('/') - 1) + 1);
    // The course file: found where a race looks for it, and loaded as a race loads it; a recipe's built as the Vfs
    // builds it for the race (vfs.h).
    std::string path, unfit; // (why the file cannot be raced on)
    const bool recipe = course::is_course_recipe(*ini);
    course::CourseConditions conditions;
    course::CourseWeather weather;
    try {
        weather = course::course_weather(*ini);
    } catch (const std::exception& e) {
        return fail(e.what());
    }
    if (recipe) {
        try {
            conditions = course::course_conditions(*ini);
            const RecipeCheck c = check_recipe(file, sources, *ini, id, root.empty() ? "." : root.substr(0, root.size() - 1), read);
            if (!c.not_built.empty()) throw FormatError(c.not_built);
            path = "the recipe", unfit = c.not_raced;
        } catch (const std::exception& e) {
            return fail(std::string("recipe: ") + e.what());
        }
    } else {
        std::optional<Bytes> data;
        for (const char* dir : {"courses/US/", "courses/", "courses/UK/", "courses/EU/", "courses/JP/"})
            if ((data = read(path = dir + id))) break;
        if (!data) return fail("no course file: put it at files/courses/US/" + id);
        try {
            unfit = course_file_error(*data, id);
        } catch (const std::bad_alloc& e) {
            unfit = e.what();
        }
    }
    // The course's category (its tires; Course::surface): 0 tarmac, 1 wet, 2 dirt. Its own surface, else its base
    // course's, else tarmac; then the road's condition (a dry road makes a wet course tarmac).
    u8 category = surface == "dirt" ? 2 : 0;
    if (const std::optional<std::string> base = ini->get("course", "base"); recipe && base && !own_surface && !course::recipe_value_is_file(*base))
        if (const ByteSpan* b = record(TableId::Course, db::id_hash(*base)); b && b->size() > 8) category = (*b)[8];
    if (conditions.wet && *conditions.wet) {
        if (category == 2) return fail(own_surface ? "surface = dirt and road = wet: a course is one or the other" : "road = wet on a dirt course: a course is one or the other");
        category = 1;
    } else if (conditions.wet && category == 1) category = 0;
    if (!unfit.empty()) return fail(path + " is not a course file the game can race on (" + unfit + ")");
    const std::string name = ini->get("course", "name").value_or(id);
    // The disc's first record, with this course's key, surface, label and name.
    const ByteSpan first = table(TableId::Course).records[0];
    Bytes r(first.begin(), first.end());
    if (r.size() < 14) r.resize(14, 0);
    for (size_t k = 0; k < 8; ++k) r[k] = u8(key >> (8 * k));
    r[8] = category;
    const u16 label_at = add_string(id), name_at = add_unistring(name);
    r[10] = u8(label_at), r[11] = u8(label_at >> 8);
    r[12] = u8(name_at), r[13] = u8(name_at >> 8);
    add_label(id);
    put_record(TableId::Course, std::move(r));
    // Pictures: relative to the mod folder.
    auto picture = [&](const char* field) {
        const std::string p = ini->get("course", field).value_or("");
        return p.empty() || p[0] == '/' || p.find("://") != std::string::npos ? p : root + p;
    };
    mod_courses_.push_back({id, name, picture("icon"), picture("logo"), picture("map"), picture("picture"), weather});
    return true;
}

bool CarDatabase::mod_course(const std::string& label) const {
    return std::any_of(mod_courses_.begin(), mod_courses_.end(), [&](const ModCourse& c) { return c.label == label; });
}

course::CourseWeather CarDatabase::course_weather(const std::string& label) const {
    for (const ModCourse& c : mod_courses_)
        if (c.label == label) return c.weather;
    return {};
}

void CarDatabase::add_mod_event(ModEvent e) {
    for (ModEvent& x : mod_events_)
        if (x.series == e.series) {
            x = std::move(e);
            return;
        }
    mod_events_.push_back(std::move(e));
}

const ModEvent* CarDatabase::mod_event(const std::string& code) const {
    if (code.empty() || code[0] != kModEventPrefix) return nullptr;
    for (const ModEvent& e : mod_events_) {
        if (code == e.champ) return &e;
        for (const std::string& r : e.races)
            if (r == code) return &e;
    }
    return nullptr;
}

void CarDatabase::add_mod_maker(ModMaker m) {
    for (ModMaker& x : mod_makers_)
        if (x.id == m.id) {
            x = std::move(m);
            return;
        }
    mod_makers_.push_back(std::move(m));
}

const ModCar* CarDatabase::mod_car(const std::string& l) const {
    for (const ModCar& m : mod_cars_)
        if (m.label == l) return &m;
    return nullptr;
}

PartInfo CarDatabase::part_info(ByteSpan r, bool tire, size_t price_at) const {
    PartInfo p;
    p.label = label(rd64(r, 0));
    p.car = label(rd64(r, 8));
    p.stage = r[16];
    // Tire records end with id slots; their price sits at +0x14.
    p.price = rd32(r, tire ? 0x14 : price_at ? price_at : r.size() - 4);
    return p;
}

// Where a part table's price is when it is not the record's last word: the gear table's stays at +0x2C (GT3's last
// word) in Gran Turismo Concept's 56-byte records, which append to GT3's 48.
static size_t price_offset(TableId t) { return t == TableId::Gear ? 0x2C : 0; }

// Which table each of the archive's 36 holds. See car_database.h.
std::array<TableId, size_t(TableId::Count)> table_layout(std::span<const db::Table> tables) {
    std::array<TableId, size_t(TableId::Count)> layout;
    for (size_t i = 0; i < layout.size(); ++i) layout[i] = TableId(int(i));
    constexpr size_t kFirst = size_t(TableId::Car), kCount = size_t(TableId::Count);
    if (tables.size() != kCount) return layout;
    // The six by record size: one of 504 (events), one of 16 (courses), two of 264 and two of 272. Anything else
    // (a test's or a tool's tables) stays in GT3's order.
    std::vector<size_t> r264, r272, r504, r16;
    for (size_t i = kFirst; i < kCount; ++i) {
        switch (tables[i].record_size) {
        case kCarRecordSize: r264.push_back(i); break;
        case kVariantRecordSize: r272.push_back(i); break;
        case kEventRecordSize: r504.push_back(i); break;
        case kCourseRecordSize: r16.push_back(i); break;
        default: return layout;
        }
    }
    if (r264.size() != 2 || r272.size() != 2 || r504.size() != 1 || r16.size() != 1) return layout;
    auto ids_of = [&](size_t i) {
        std::unordered_set<u64> ids;
        for (size_t r = 0; r < tables[i].size(); ++r) ids.insert(tables[i].id_of(r));
        return ids;
    };
    // Cars: the 264-byte table that holds the base cars of the two 272-byte tables (their +8). The other 264-byte
    // table is the regulations. Neither holding one (no variants): file order, cars first, as GT3.
    const std::unordered_set<u64> a264 = ids_of(r264[0]), b264 = ids_of(r264[1]);
    size_t in_a = 0, in_b = 0;
    for (size_t t : r272)
        for (ByteSpan r : tables[t].records) in_a += a264.count(rd64(r, 8)), in_b += b264.count(rd64(r, 8));
    const bool cars_second = in_b > in_a;
    // Variants: the 272-byte table that fills more of the events' 32 entry slots (+0x10..); the other is the arcade
    // cars (a few events enter those too). A tie (no events): file order, variants first, as in both known layouts.
    const std::unordered_set<u64> a272 = ids_of(r272[0]), b272 = ids_of(r272[1]);
    size_t ev_a = 0, ev_b = 0;
    for (ByteSpan r : tables[r504[0]].records)
        for (size_t k = 0; k < 32; ++k) ev_a += a272.count(rd64(r, 0x10 + k * 8)), ev_b += b272.count(rd64(r, 0x10 + k * 8));
    const bool variants_second = ev_b > ev_a;
    layout[r264[cars_second ? 1 : 0]] = TableId::Car;
    layout[r264[cars_second ? 0 : 1]] = TableId::Regulation;
    layout[r272[variants_second ? 1 : 0]] = TableId::CarVariant;
    layout[r272[variants_second ? 0 : 1]] = TableId::ArcadeCar;
    layout[r504[0]] = TableId::Event;
    layout[r16[0]] = TableId::Course;
    return layout;
}

void CarDatabase::decode() {
    cars_.clear();
    variants_.clear();
    arcade_.clear();
    courses_.clear();
    regulations_.clear();
    events_.clear();
    car_index_.clear();
    variant_index_.clear();
    event_index_.clear();
    model_index_.clear();

    const CarNameFields names = car_name_fields(language_);
    for (ByteSpan r : table(TableId::Car).records) {
        if (r.size() < kCarRecordSize) throw FormatError("car record too small");
        Car c;
        c.label = label(rd64(r, 0));
        for (size_t i = 0; i < c.parts.size(); ++i) c.parts[i] = rd64(r, 8 + i * 8);
        c.maker_id = rd16(r, 0xE0);
        c.brand_id = rd16(r, 0xE2);
        c.name = pu(r, names.name);
        c.name_alt = pu(r, names.second);
        c.latin_name = language_ == Language::JP ? pu(r, 0xE4) : c.name;
        c.latin_name_alt = language_ == Language::JP ? pu(r, 0xE6) : c.name_alt;
        if (c.label.empty()) c.label = ps(r, 0xE8);
        c.year = rd16(r, 0xEA);
        c.price = rd32(r, 0xEC);
        c.flags = r[0xF0];
        c.maker = pu(r, 0x104);
        c.bytes = r;
        car_index_[c.label] = cars_.size();
        cars_.push_back(std::move(c));
    }
    for (size_t i = 0; i < cars_.size(); ++i) {
        std::string m = model_of(cars_[i]);
        if (!m.empty()) model_index_.emplace(m, i);
    }

    auto variants = [&](TableId t, std::vector<CarVariant>& out) {
        for (ByteSpan r : table(t).records) {
            CarVariant v;
            v.label = label(rd64(r, 0));
            v.car = label(rd64(r, 8));
            for (size_t i = 0; i < v.parts.size(); ++i) v.parts[i] = rd64(r, 16 + i * 8);
            v.settings = r.subspan(0xE8);
            v.bytes = r;
            out.push_back(std::move(v));
        }
    };
    variants(TableId::CarVariant, variants_);
    variants(TableId::ArcadeCar, arcade_);
    for (size_t i = 0; i < variants_.size(); ++i) variant_index_[variants_[i].label] = i;

    for (ByteSpan r : table(TableId::Course).records) {
        Course c;
        c.label = label(rd64(r, 0));
        if (c.label.empty()) c.label = ps(r, 10);
        c.surface = r[8];
        c.name = pu(r, 12);
        if (c.name == "-") c.name.clear();
        courses_.push_back(std::move(c));
    }

    for (ByteSpan r : table(TableId::Regulation).records) {
        Regulation g;
        g.label = label(rd64(r, 0));
        for (size_t o = 8; o + 8 <= r.size(); o += 8) {
            std::string s = label(rd64(r, o));
            if (!s.empty() && s != "-----") g.cars.push_back(std::move(s));
        }
        regulations_.push_back(std::move(g));
    }

    for (ByteSpan r : table(TableId::Event).records) {
        if (r.size() < kEventRecordSize) throw FormatError("event record too small");
        Event e;
        e.label = label(rd64(r, 0));
        e.course = label(rd64(r, 8));
        for (size_t k = 0; k < 32; ++k) {
            u64 id = rd64(r, 16 + k * 8);
            std::string s = label(id);
            if (s == "-" || id == db::id_hash("-")) continue;
            e.entries.push_back(s.empty() ? "?" : s);
        }
        u64 reg = rd64(r, 0x190);
        if (reg != db::id_hash("-")) e.regulation = label(reg);
        e.race_mode = label(rd64(r, 0x1E8));
        e.laps = r[0x199];
        e.cars_in_race = r[0x1B5];
        e.bytes = r;
        event_index_[e.label] = events_.size();
        events_.push_back(std::move(e));
    }
}

const Car* CarDatabase::car(const std::string& l) const {
    auto it = car_index_.find(l);
    return it == car_index_.end() ? nullptr : &cars_[it->second];
}

const Car* CarDatabase::car_by_model(const std::string& m) const {
    auto it = model_index_.find(m);
    return it == model_index_.end() ? nullptr : &cars_[it->second];
}

std::string CarDatabase::model_of(const Car& c) const {
    auto b = body(c.parts[5]);
    return b ? b->model : std::string();
}

DriverSide CarDatabase::driver_side(const Car& c, DriverSide body) const {
    if (const ModCar* m = mod_car(c.label); m && m->driver_side) return *m->driver_side;
    return body != DriverSide::Unknown ? body : country_driver_side(maker_country(c));
}

std::string_view CarDatabase::maker_country(const Car& c) const {
    const auto it = maker_countries_.find(c.maker_id);
    return it == maker_countries_.end() ? std::string_view{} : std::string_view(it->second);
}

const CarVariant* CarDatabase::variant(const std::string& l) const {
    auto it = variant_index_.find(l);
    return it == variant_index_.end() ? nullptr : &variants_[it->second];
}

const Event* CarDatabase::event(const std::string& l) const {
    auto it = event_index_.find(l);
    return it == event_index_.end() ? nullptr : &events_[it->second];
}

std::optional<PartInfo> CarDatabase::part(TableId t, u64 id) const {
    const ByteSpan* r = record(t, id);
    if (!r || !is_part_table(t)) return std::nullopt;
    return part_info(*r, t == TableId::FrontTire || t == TableId::RearTire, price_offset(t));
}

std::vector<PartInfo> CarDatabase::parts_for(TableId t, const std::string& car_label) const {
    std::vector<PartInfo> out;
    if (!is_part_table(t)) return out;
    u64 code = db::id_hash(car_label);
    for (ByteSpan r : table(t).records)
        if (rd64(r, 8) == code) out.push_back(part_info(r, t == TableId::FrontTire || t == TableId::RearTire, price_offset(t)));
    std::stable_sort(out.begin(), out.end(), [](const PartInfo& a, const PartInfo& b) { return a.stage < b.stage; });
    return out;
}

std::optional<Engine> CarDatabase::engine(u64 id) const {
    const ByteSpan* p = record(TableId::Engine, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Engine e;
    e.part.label = label(rd64(r, 0));
    e.part.car = label(rd64(r, 8));
    e.layout = pu(r, 0x10);
    e.valvetrain = pu(r, 0x12);
    e.aspiration = pu(r, 0x14);
    e.sound_id = rd16(r, 0x16);
    e.displacement = ps(r, 0x38);
    e.power_ps = rd16(r, 0x3A);
    e.power_rpm = pu(r, 0x3C);
    e.torque_kgfm = rd16(r, 0x3E) / 100.0f;
    e.torque_rpm = pu(r, 0x40);
    e.torque_scale_pct = r[0x42];
    e.unknown_43 = r[0x43];
    e.unknown_44 = r[0x44];
    e.rpm_limit_x100 = r[0x45];
    e.unknown_46 = r[0x46];
    size_t n = std::min<size_t>(r[0x57], 16);
    for (size_t i = 0; i < n; ++i) {
        e.rpm.push_back(u16(r[0x47 + i] * 100));
        e.torque.push_back(rd16(r, 0x18 + i * 2) / 100.0f);
    }
    return e;
}

std::optional<Chassis> CarDatabase::chassis(u64 id) const {
    const ByteSpan* p = record(TableId::Chassis, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Chassis c;
    c.part.label = label(rd64(r, 0));
    c.part.car = label(rd64(r, 8));
    c.front_weight_pct = r[0x10];
    c.length_mm = rd16(r, 0x14);
    c.height_mm = rd16(r, 0x16);
    c.wheelbase_mm = rd16(r, 0x18);
    c.weight_kg = rd16(r, 0x1A);
    c.unknown_1c = r[0x1C];
    c.unknown_1d = r[0x1D];
    return c;
}

std::optional<Body> CarDatabase::body(u64 id) const {
    const ByteSpan* p = record(TableId::RacingModify, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Body b;
    b.part.label = label(rd64(r, 0));
    b.part.car = label(rd64(r, 8));
    b.part.stage = r[0x10];
    b.model = label(rd64(r, 0x18));
    for (size_t i = 0; i < 4; ++i) b.inertia[i] = read_le<float>(r, 0x20 + i * 4);
    b.weight_permille = rd16(r, 0x30);
    b.front_tread_mm = rd16(r, 0x32);
    b.rear_tread_mm = rd16(r, 0x34);
    b.width_mm = rd16(r, 0x36);
    b.inertia_pct = r[0x38];
    b.unknown_44 = read_le<float>(r, 0x44);
    return b;
}

std::optional<Drivetrain> CarDatabase::drivetrain(u64 id) const {
    const ByteSpan* p = record(TableId::Drivetrain, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Drivetrain d;
    d.part = part_info(r);
    for (size_t i = 0; i < 3; ++i) d.front_torque[i] = r[0x11 + i];
    d.drive_type = r[0x14];
    d.awd_system = r[0x15];
    for (size_t i = 0; i < d.params.size(); ++i) d.params[i] = rd16(r, 0x16 + i * 2);
    return d;
}

std::optional<Gearbox> CarDatabase::gearbox(u64 id) const {
    const ByteSpan* p = record(TableId::Gear, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Gearbox g;
    g.part = part_info(r, false, price_offset(TableId::Gear));
    g.gears = r[0x11];
    auto ratio = [&](size_t off) { return s16(rd16(r, off)) / 1000.0f; };
    g.reverse = ratio(0x12);
    for (size_t i = 0; i < std::min<size_t>(g.gears, 7); ++i) g.ratios.push_back(ratio(0x14 + i * 2));
    g.final_drive = ratio(0x22);
    g.final_max = ratio(0x24);
    g.final_min = ratio(0x26);
    g.adjustable = r[0x28] != 0;
    for (size_t i = 0; i < 3; ++i) g.auto_setting[i] = r[0x29 + i];
    return g;
}

std::optional<Turbo> CarDatabase::turbo(u64 id) const {
    const ByteSpan* p = record(TableId::TurbineKit, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Turbo t;
    t.part = part_info(r);
    for (size_t i = 0; i < t.bytes.size(); ++i) t.bytes[i] = r[0x11 + i];
    t.power_pct = rd16(r, 0x1C);
    t.response_pct = r[0x1B];
    return t;
}

std::optional<Tire> CarDatabase::tire(TableId t, u64 id) const {
    const ByteSpan* p = record(t, id);
    if (!p) return std::nullopt;
    ByteSpan r = *p;
    Tire x;
    x.part = part_info(r, true);
    x.size = id_label(r, 0x18);
    for (size_t i = 0; i < 4; ++i) {
        x.compound[i] = id_label(r, 0x20 + i * 8);
        x.force_vol[i] = id_label(r, 0x40 + i * 8);
    }
    return x;
}

CarDatabase::EngineSound CarDatabase::engine_sound(u64 engine, u64 muffler, u64 turbo) const {
    EngineSound s;
    if (const ByteSpan* e = record(TableId::Engine, engine)) {
        s.id = rd16(*e, 0x16);
        if (const ModCar* mc = mod_car(label(rd64(*e, 8)))) s.dir = mc->sound_dir; // (an exported car's own banks)
    }
    if (const ByteSpan* m = record(TableId::Muffler, muffler)) s.variant = (*m)[0x10];
    if (const ByteSpan* t = record(TableId::TurbineKit, turbo); t && (*t)[0x11]) s.variant += 4;
    return s;
}

CarDatabase::Summary CarDatabase::summarize(const Car& c) const {
    Summary s;
    s.name = c.name;
    s.maker = c.maker;
    s.year = c.year;
    s.price = c.price;
    if (auto e = engine(c.parts[6])) {
        s.aspiration = e->aspiration;
        s.layout = e->layout + " " + e->valvetrain;
        s.displacement = e->displacement;
        s.power_ps = e->power_ps;
        s.power_rpm = e->power_rpm;
        s.torque_kgfm = e->torque_kgfm;
        s.torque_rpm = e->torque_rpm;
    }
    if (auto ch = chassis(c.parts[3])) {
        s.weight_kg = ch->weight_kg;
        s.length_mm = ch->length_mm;
        s.height_mm = ch->height_mm;
        s.wheelbase_mm = ch->wheelbase_mm;
        s.front_weight_pct = ch->front_weight_pct;
    }
    if (auto b = body(c.parts[5])) {
        s.model = b->model;
        s.width_mm = b->width_mm;
    }
    if (auto d = drivetrain(c.parts[13])) s.drive = drive_type_name(d->drive_type);
    if (auto g = gearbox(c.parts[18])) {
        s.gears = g->gears;
        s.final_drive = g->final_drive;
        s.ratios = g->ratios;
    }
    if (auto t = tire(TableId::FrontTire, c.parts[22])) s.front_tire = t->compound[0] + " " + t->size;
    if (auto t = tire(TableId::RearTire, c.parts[23])) s.rear_tire = t->compound[0] + " " + t->size;
    return s;
}

} // namespace gt3r::data
