#include "game/data/mod_events.h"

#include "base/file.h"
#include "base/log.h"
#include "formats/db/gt_db.h"
#include "game/gt_parts.h"
#include "sim/exact/params_build.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <map>

namespace gt3r::data {

namespace {

// Event record fields (docs/formats/database.md "Event (table 32)").
constexpr size_t kLabel = 0x000, kCourse = 0x008, kEntries = 0x010, kPaints = 0x110, kRegulation = 0x190;
constexpr size_t kLaps = 0x199, kLicense = 0x19B, kCars = 0x1B5, kSpecial = 0x1D2, kPrize = 0x1D4, kBonus = 0x1E2;
constexpr size_t kTimeLimit = 0x1E4, kLeague = 0x1E5, kClass = 0x1F4, kAspiration = 0x1F5, kDrive = 0x1F6;
constexpr size_t kMinSize = 0x1F8;
constexpr size_t kDriving = 0x19C, kDrivingEnd = 0x1B4; // CPU cars' grip and driver percentages per driveline class (ai §9.2)
constexpr size_t kStartSpeed = 0x198, kCountdown = 0x1F2, kStartType = 0x1F3; // the start (docs/formats/database.md)
constexpr size_t kWear = 0x1BD, kWearEnd = 0x1C4;                           // tire wear (physics §8.1)
constexpr size_t kBand = 0x1B7, kBandEnd = 0x1BD; // the rubber band: slow-down, speed-up (sim::exact race_config +0x24 .. +0x2A)
constexpr u8 kRollingStart = 3;
constexpr size_t kPoolSize = 32;
constexpr u8 kDirtTires = 9; // +0x1D2: dirt tyres required
constexpr u8 kSurfaceDirt = 2; // course +0x08

void put8(Bytes& b, size_t o, u8 v) {
    if (o < b.size()) b[o] = v;
}
void put16(Bytes& b, size_t o, u16 v) {
    if (o + 2 <= b.size()) std::memcpy(b.data() + o, &v, 2);
}
void put32(Bytes& b, size_t o, u32 v) {
    if (o + 4 <= b.size()) std::memcpy(b.data() + o, &v, 4);
}
void put64(Bytes& b, size_t o, u64 v) {
    if (o + 8 <= b.size()) std::memcpy(b.data() + o, &v, 8);
}

// Value text without a trailing " ; comment" / " # comment".
std::string value_text(std::string_view v) {
    for (size_t i = 1; i < v.size(); ++i)
        if ((v[i] == ';' || v[i] == '#') && (v[i - 1] == ' ' || v[i - 1] == '\t')) {
            v = v.substr(0, i);
            break;
        }
    return std::string(trim(v));
}

std::optional<long> integer(const std::string& s) {
    if (s.empty()) return std::nullopt;
    char* end = nullptr;
    long v = std::strtol(s.c_str(), &end, 10);
    if (end == s.c_str() || *end) return std::nullopt;
    return v;
}

template <size_t N>
int keyword(const std::string& v, const char* const (&names)[N], const char* what, const std::string& file_key,
            std::vector<std::string>* warnings) {
    std::string l = to_lower(v);
    if (l.empty()) return 0;
    for (size_t i = 0; i < N; ++i)
        if (l == names[i]) return int(i);
    if (warnings) warnings->push_back(file_key + ": unknown " + what + " '" + v + "'");
    return 0;
}

const char* const kLicenses[] = {"none", "b", "a", "ib", "ia", "s", "r"};
const char* const kLevels[] = {"", "easy", "normal", "hard"};
const char* const kDrives[] = {"any", "ff", "fr", "4wd", "mr", "rr"};
const char* const kAspirations[] = {"any", "na", "turbo"};
const char* const kClasses[] = {"any", "race", "tuned", "stock"};
const char* const kSkills[] = {"league", "easy", "normal", "hard", "professional"};
const char* const kStarts[] = {"league", "standing", "rolling"};
const char* const kWears[] = {"league", "off", "on"};
const char* const kCatchUps[] = {"league", "off", "on"};
const char* const kGrids[] = {"drawn", "listed"};
const char* const kTireRules[] = {"", "standard tires", "standard or sports tires", "dirt tires", "snow tires"};
const char* const kCountryNames[] = {"", "Japan", "USA", "UK", "Italy", "France", "Germany", "Europe"};

// "car:color, car, tune:<name>:color" (a carcolor id; none = drawn at the race start).
std::vector<ModEventCar> parse_lineup(const std::string& text) {
    std::vector<ModEventCar> out;
    for (std::string_view part : split(text, ',')) {
        std::string_view p = trim(part);
        if (p.empty()) continue;
        std::vector<std::string_view> f = split(p, ':');
        ModEventCar c;
        c.label = std::string(trim(f[0]));
        if (c.label == "tune" && f.size() > 1) { // "tune:<name>[:color]"
            c.label += ":" + std::string(trim(f[1]));
            f.erase(f.begin());
        }
        if (f.size() > 1 && !trim(f[1]).empty()) c.color = u32(std::strtoul(std::string(trim(f[1])).c_str(), nullptr, 0));
        if (!c.label.empty()) out.push_back(std::move(c));
    }
    return out;
}

std::string format_lineup(const std::vector<ModEventCar>& cars) {
    std::string s;
    for (const ModEventCar& c : cars) {
        if (!s.empty()) s += ", ";
        s += c.label;
        if (c.color != 0xFFFFFFFFu) s += ":" + std::to_string(c.color);
    }
    return s;
}

bool yes(const std::string& v) {
    std::string l = to_lower(v);
    return l == "yes" || l == "on" || l == "true" || l == "1";
}

// A path in the file: relative to the mod folder (the parent of events/), else as it is.
std::string mod_path(const std::string& def_file, const std::string& p) {
    if (p.empty() || p[0] == '/' || p.find("://") != std::string::npos) return p;
    std::string dir = def_file.substr(0, def_file.find_last_of('/') + 1);
    const std::string sub = "/events/";
    if (dir.size() >= sub.size() && dir.compare(dir.size() - sub.size(), sub.size(), sub) == 0)
        dir.resize(dir.size() - sub.size() + 1);
    return dir + p;
}

u64 fnv(std::string_view s) {
    u64 h = 0xcbf29ce484222325ull;
    for (char c : s) h = (h ^ u8(c)) * 0x100000001b3ull;
    return h;
}

// The disc event a race is cloned from: the definition's base, else a GT Mode race of the disc (a
// championship's round for a championship).
const Event* base_event(const CarDatabase& db, const ModEventDef& def) {
    auto usable = [](const Event* e) { return e && e->bytes.size() >= kMinSize && e->race_mode == "RACE_MODE_SINGLE"; };
    if (const Event* e = db.event(def.base); !def.base.empty() && usable(e)) return e;
    auto ends = [](const std::string& s, const char* t) {
        size_t n = std::strlen(t);
        return s.size() >= n && s.compare(s.size() - n, n, t) == 0;
    };
    const Event* any = nullptr;
    for (const Event& e : db.events()) {
        if (e.label.empty() || e.label[0] != 'G' || !usable(&e) || e.cars_in_race < 2) continue;
        if (!any) any = &e;
        if (ends(e.label, def.championship ? "_0501" : "_0001")) return &e;
    }
    return any;
}

bool known_car(const CarDatabase& db, const std::string& label) { return db.car(label) || db.variant(label); }

// The disc race a race's start or tire wear is copied from: the first GT Mode race (a series race or an endurance
// race) `want` takes.
template <class F>
const Event* rule_source(const CarDatabase& db, F want) {
    for (const Event& e : db.events())
        if (!e.label.empty() && (e.label[0] == 'G' || e.label[0] == 'E') && e.bytes.size() >= kMinSize &&
            (e.race_mode == "RACE_MODE_SINGLE" || e.race_mode == "RACE_MODE_ENDULANCE") && want(e))
            return &e;
    return nullptr;
}

// Copies bytes [from, to) of a disc race over a record.
void copy_bytes(Bytes& b, const Event* src, size_t from, size_t to) {
    if (src && b.size() >= to) std::copy(src->bytes.begin() + std::ptrdiff_t(from), src->bytes.begin() + std::ptrdiff_t(to), b.begin() + std::ptrdiff_t(from));
}

} // namespace

const char* const kModEventTires[5] = {"any", "standard", "sports", "dirt", "snow"};
const char* const kModEventCountries[8] = {"any", "japan", "usa", "uk", "italy", "france", "germany", "europe"};

std::optional<std::array<u64, 27>> mod_event_tune_parts(const CarDatabase& db, const ModEventTune& t,
                                                        std::vector<std::string>* left_out) {
    const Car* car = db.car(t.car);
    if (!car) return std::nullopt;
    std::array<u64, 27> parts = car->parts;
    for (const std::string& item : t.parts) {
        const game::ShopItem* si = game::shop_item(item);
        std::optional<game::PartOffer> p = si ? game::find_part(db, t.car, si->goods) : std::nullopt;
        const int slot = si ? game::part_slot(game::goods_info(si->goods).table) : -1;
        if (!p || slot < 0) {
            if (left_out) left_out->push_back(item);
            continue;
        }
        parts[size_t(slot)] = p->id;
        if (const int rear = game::rear_tire_goods(si->goods); rear >= 0) // (tyres come as a pair)
            if (std::optional<game::PartOffer> rp = game::find_part(db, t.car, rear))
                if (const int rs = game::part_slot(game::goods_info(rear).table); rs >= 0) parts[size_t(rs)] = rp->id;
    }
    return parts;
}

std::string mod_event_skill_event(const CarDatabase& db, int skill, bool dirt) {
    static const char kLevel[] = "ENHP";
    std::string code = std::string("A") + kLevel[std::clamp(skill, 0, 3)] + (dirt ? "AD" : "ST") + "0001";
    return db.event(code) ? code : std::string();
}

const char* license_key(int v) { return kLicenses[std::clamp(v, 0, 6)]; }
const char* drivetrain_key(int v) { return kDrives[std::clamp(v, 0, 5)]; }
const char* aspiration_key(int v) { return kAspirations[std::clamp(v, 0, 2)]; }
const char* car_class_key(int v) { return kClasses[std::clamp(v, 0, 3)]; }

int mod_event_player_slot(size_t opponents, int place) {
    return place > 0 ? std::min(place - 1, int(opponents)) : int(opponents);
}

std::vector<int> mod_event_places(size_t opponents, int place) {
    std::vector<int> slots(opponents + 1);
    slots[0] = mod_event_player_slot(opponents, place);
    for (size_t i = 0; i < opponents; ++i) slots[i + 1] = int(i) + (int(i) >= slots[0]);
    return slots;
}

std::optional<int> mod_event_scale(std::string_view text) {
    const std::string t = to_lower(std::string(trim(text)));
    if (t == "default") return 0;
    if (t == "1x") return 1;
    if (t == "2x") return 2;
    if (t == "4x") return 4;
    return std::nullopt;
}

const char* mod_event_scale_key(int scale) { return scale == 1 ? "1x" : scale == 2 ? "2x" : scale == 4 ? "4x" : "default"; }

bool mod_event_rule_section(std::string_view section) {
    const auto dot = section.find('.');
    if (!section.starts_with("race") || dot == section.npos) return false;
    const auto key = section.substr(dot + 1);
    return key == "rules" || key.starts_with("car") || key.starts_with("corner");
}

std::optional<ModEventDef> parse_mod_event(std::string_view text, const std::string& id, std::string* error,
                                           std::vector<std::string>* warnings, int round_limit) {
    IniDocument ini = IniDocument::parse(text);
    ModEventDef d;
    d.id = id;
    auto get = [&](const char* sec, const char* key) { return value_text(ini.get(sec, key).value_or("")); };
    d.game = to_lower(get("event", "game"));
    if (!d.game.empty() && d.game != "gt3" && d.game != "gt4" && d.game != "tt") {
        if (error) *error = "[event] game must be gt3, gt4 or tt";
        return std::nullopt;
    }
    d.title = get("event", "title");
    d.description = get("event", "description");
    if (const IniDocument::Section* ev = ini.find("event"))
        for (const auto& [key, raw] : ev->entries) {
            const std::string k = to_lower(key);
            const bool title = k.rfind("title.", 0) == 0;
            if (!title && k.rfind("description.", 0) != 0) continue;
            const std::string v = value_text(raw);
            if (v.empty()) continue;
            const std::string code(trim(std::string_view(key).substr(title ? 6 : 12)));
            if (const std::string lang = mod_event_language(code); !lang.empty()) (title ? d.titles : d.descriptions)[lang] = v;
            else if (warnings)
                warnings->push_back("[event] " + key + ": unknown language '" + code + "' (JP, US, GB, FR, DE, IT, ES, PT, KR, CN, TW)");
        }
    d.level = kLevels[keyword(get("event", "level"), kLevels, "level", "[event] level", warnings)];
    d.picture = get("event", "picture");
    d.icon = get("event", "icon");
    d.league = get("event", "league");
    d.base = get("event", "base");
    d.championship = yes(get("event", "championship"));
    {
        size_t k = 0;
        const std::string prizes = get("event", "prizes"); // (split's views point into it)
        for (std::string_view p : split(prizes, ','))
            if (k < d.prizes.size()) d.prizes[k++] = u32(std::max(0L, integer(std::string(trim(p))).value_or(0)));
    }
    d.bonus = u32(std::max(0L, integer(get("event", "bonus")).value_or(0)));
    // "car:paint, car" (a carcolor id; none = a random paint); files before the roulette name one car.
    if (const std::string cars = get("event", "prize_cars"); !cars.empty()) {
        for (std::string_view part : split(cars, ',')) {
            std::vector<std::string_view> f = split(trim(part), ':');
            if (f.empty() || trim(f[0]).empty()) continue;
            if (d.prize_cars.size() >= size_t(ModEventDef::kMaxPrizeCars)) {
                if (warnings) warnings->push_back("[event] prize_cars: at most 4 cars, the rest left out");
                break;
            }
            ModEventPrize p{std::string(trim(f[0])), -1};
            if (f.size() > 1) p.paint = int(integer(std::string(trim(f[1]))).value_or(-1));
            d.prize_cars.push_back(std::move(p));
        }
    } else if (std::string car = get("event", "prize_car"); !car.empty()) {
        d.prize_cars.push_back({std::move(car), int(integer(get("event", "prize_paint")).value_or(-1))});
    }
    {
        const std::string points = get("event", "points");
        for (std::string_view p : split(points, ',')) {
            if (trim(p).empty()) continue;
            if (d.points.size() >= size_t(ModEventDef::kMaxPoints)) {
                if (warnings) warnings->push_back("[event] points: at most 32 places, the rest left out");
                break;
            }
            d.points.push_back(int(std::clamp<long>(integer(std::string(trim(p))).value_or(0), 0, ModEventDef::kMaxPointsValue)));
        }
    }
    d.license = keyword(get("entry", "license"), kLicenses, "licence", "[entry] license", warnings);
    d.drivetrain = keyword(get("entry", "drivetrain"), kDrives, "drivetrain", "[entry] drivetrain", warnings);
    d.aspiration = keyword(get("entry", "aspiration"), kAspirations, "aspiration", "[entry] aspiration", warnings);
    d.car_class = keyword(get("entry", "cars"), kClasses, "car type", "[entry] cars", warnings);
    const std::string allowed = get("entry", "allowed");
    for (std::string_view c : split(allowed, ','))
        if (!trim(c).empty()) d.allowed.emplace_back(trim(c));
    // A number from `lo` to `hi`, rounded to steps of `step`; 0 when the key is not there.
    auto number = [&](const std::string& sec, const char* key, int lo, int hi, int step) {
        const std::string v = get(sec.c_str(), key);
        if (v.empty()) return 0;
        const std::optional<long> n = integer(v);
        if (!n || *n < lo || *n > hi) {
            if (warnings)
                warnings->push_back("[" + sec + "] " + key + ": a number from " + std::to_string(lo) + " to " + std::to_string(hi) +
                                    ", not '" + v + "'");
            return 0;
        }
        return step > 1 ? int((*n + step / 2) / step * step) : int(*n);
    };
    // The limits (ModEventLimits): a value it does not take is left out with a warning.
    {
        ModEventLimits& l = d.limits;
        // No key, or a value it does not take: -1; `any`: 0.
        const std::string tires = get("entry", "tires");
        l.tires = keyword(tires, kModEventTires, "tire rule", "[entry] tires", warnings);
        if (l.tires == 0 && to_lower(tires) != kModEventTires[0]) l.tires = -1;
        l.country = keyword(get("entry", "country"), kModEventCountries, "country", "[entry] country", warnings);
        l.min_power = number("entry", "min_power", 10, 2550, 10);
        l.max_weight = number("entry", "max_weight", 10, 2550, 10);
        l.max_length = number("entry", "max_length", 100, 25500, 100);
        if (const std::string y = get("entry", "years"); !y.empty()) {
            const size_t dash = y.find('-');
            const std::optional<long> from = integer(std::string(trim(std::string_view(y).substr(0, dash)))),
                                      to = dash == std::string::npos ? from : integer(std::string(trim(std::string_view(y).substr(dash + 1))));
            const bool open_from = dash == 0, open_to = dash != std::string::npos && dash + 1 == y.size();
            auto year = [](const std::optional<long>& v) { return v && *v >= 1900 && *v <= 2100; };
            if ((open_from || year(from)) && (open_to || year(to)) && !(open_from && open_to) && (open_from || open_to || *from <= *to))
                l.year_from = open_from ? 0 : int(*from), l.year_to = open_to ? 0 : int(*to);
            else if (warnings)
                warnings->push_back("[entry] years: a model year or a range such as 1970-1979, -1979 or 1990-, not '" + y + "'");
        }
    }
    d.field = parse_lineup(get("field", "opponents"));
    for (int k = 1; k <= round_limit; ++k) {
        const std::string sec = "race" + std::to_string(k);
        if (!ini.find(sec)) break;
        ModEventRace r;
        r.course = get(sec.c_str(), "course");
        r.laps = int(std::clamp<long>(integer(get(sec.c_str(), "laps")).value_or(3), 1, 99));
        const std::string section = to_lower(get(sec.c_str(), "section"));
        r.section = section == "true" || section == "1" || section == "yes";
        auto fraction = [&](const char* key) {
            const std::string value = get(sec.c_str(), key);
            char* end = nullptr;
            const float n = std::strtof(value.c_str(), &end);
            return end == value.c_str() || *end ? 0.0f : std::clamp(n, 0.0f, 1.0f);
        };
        r.section_start = fraction("section_start");
        r.section_finish = fraction("section_finish");
        if (r.section_start >= 1) r.section_start = 0; // (the lap's end is its start)
        if (r.section_finish >= 1) r.section_finish = 0;
        if (r.section && r.section_start == r.section_finish) {
            if (warnings) warnings->push_back("[" + sec + "] section: its start and finish are the same point; the race runs laps");
            r.section = false;
        }
        r.opponents = parse_lineup(get(sec.c_str(), "opponents"));
        if (const std::optional<long> cars = integer(get(sec.c_str(), "cars"))) r.cars = int(std::clamp<long>(*cars, 0, ModEventDef::kMaxOpponents));
        r.skill = keyword(get(sec.c_str(), "skill"), kSkills, "skill", "[" + sec + "] skill", warnings) - 1;
        r.start = keyword(get(sec.c_str(), "start"), kStarts, "start", "[" + sec + "] start", warnings) - 1;
        r.wear = keyword(get(sec.c_str(), "tire_wear"), kWears, "tire wear", "[" + sec + "] tire_wear", warnings) - 1;
        r.catch_up = keyword(get(sec.c_str(), "catch_up"), kCatchUps, "catch-up", "[" + sec + "] catch_up", warnings) - 1;
        for (auto [key, scale] : {std::pair{"tire_wear_scale", &r.tire_wear_scale}, {"fuel_usage_scale", &r.fuel_usage_scale}}) {
            const std::string value = get(sec.c_str(), key);
            if (value.empty()) continue;
            if (const std::optional<int> n = mod_event_scale(value)) *scale = *n;
            else if (warnings) warnings->push_back("[" + sec + "] " + key + ": default, 1x, 2x or 4x, not '" + value + "'");
        }
        if (r.tire_wear_scale && r.wear == 0) {
            if (warnings) warnings->push_back("[" + sec + "] tire_wear = off with tire_wear_scale: the scale turns wear on");
            r.wear = -1;
        }
        r.grid = keyword(get(sec.c_str(), "grid"), kGrids, "grid", "[" + sec + "] grid", warnings);
        if (const std::string place = get(sec.c_str(), "place"); !place.empty() && to_lower(place) != "last") {
            const std::optional<long> n = integer(place);
            if (n && *n >= 1) r.place = int(std::min<long>(*n, ModEventDef::kMaxOpponents + 1));
            else if (warnings) warnings->push_back("[" + sec + "] place: last or a place from 1 (pole), not '" + place + "'");
        }
        const int minutes = number(sec, "time_limit", 1, kModEventMaxTimeLimit, 1);
        if (minutes) {
            if (r.section) {
                if (warnings) warnings->push_back("[" + sec + "] time_limit: a point-to-point race runs once; left out");
            } else {
                d.limits.time_limits.resize(size_t(k) - 1, 0);
                d.limits.time_limits.push_back(minutes);
            }
        }
        std::string why;
        r.rules = rules::read(ini, sec + ".", why);
        if (r.rules) {
            for (int i = 0; i < rules::Book::kCars; ++i) {
                const int stops = r.rules->required(i);
                if (stops == 0) continue;
                if (r.section || r.laps <= stops || minutes)
                    why = "[" + sec + "] Mandatory stops need a lap race longer than the number of stops.";
                if (r.wear == 0) why = "[" + sec + "] Mandatory stops need tire wear enabled.";
                if (r.wear < 0 && !r.tire_wear_scale) r.wear = 1;
            }
        }
        if (!why.empty()) {
            if (error) *error = why;
            return std::nullopt;
        }
        d.races.push_back(std::move(r));
    }
    for (const IniDocument::Section& sec : ini.sections()) {
        // Never save a valid-looking event with an orphaned set of rules (e.g.
        // race3.corner1 after a missing race2, or an accidental race01.rules).
        if (mod_event_rule_section(sec.name)) {
            const auto part = sec.name.substr(4, sec.name.find('.') - 4);
            const auto n = integer(part);
            if (!n || *n < 1 || size_t(*n) > d.races.size() || std::to_string(*n) != part) {
                if (error) *error = "[" + sec.name + "] has no matching race";
                return std::nullopt;
            }
        }
        if (sec.name.rfind("tune:", 0) != 0) continue;
        ModEventTune t;
        t.name = sec.name.substr(5);
        t.car = get(sec.name.c_str(), "car");
        const std::string parts = get(sec.name.c_str(), "parts");
        for (std::string_view p : split(parts, ','))
            if (!trim(p).empty()) t.parts.emplace_back(trim(p));
        if (t.name.empty() || t.car.empty()) {
            if (warnings) warnings->push_back("[" + sec.name + "] needs a name and a car");
            continue;
        }
        d.tunes.push_back(std::move(t));
    }
    if (d.title.empty()) d.title = id;
    if (d.races.empty()) {
        if (error) *error = "no races ([race1] with a course)";
        return std::nullopt;
    }
    for (size_t k = 0; k < d.races.size(); ++k)
        if (d.races[k].course.empty()) {
            if (error) *error = "[race" + std::to_string(k + 1) + "] has no course";
            return std::nullopt;
        }
    return d;
}

std::string format_mod_event(const ModEventDef& d) {
    IniDocument ini;
    if (!d.game.empty()) ini.set("event", "game", d.game);
    ini.set("event", "title", d.title);
    if (!d.description.empty()) ini.set("event", "description", d.description);
    for (const auto& [lang, t] : d.titles)
        if (!t.empty()) ini.set("event", "title." + lang, t);
    for (const auto& [lang, t] : d.descriptions)
        if (!t.empty()) ini.set("event", "description." + lang, t);
    if (!d.level.empty()) ini.set("event", "level", d.level);
    if (!d.picture.empty()) ini.set("event", "picture", d.picture);
    if (!d.icon.empty()) ini.set("event", "icon", d.icon);
    if (!d.league.empty()) ini.set("event", "league", d.league);
    if (!d.base.empty()) ini.set("event", "base", d.base);
    ini.set("event", "championship", d.championship ? "yes" : "no");
    std::string prizes;
    for (u32 p : d.prizes) prizes += (prizes.empty() ? "" : ", ") + std::to_string(p);
    ini.set("event", "prizes", prizes);
    if (d.championship) ini.set("event", "bonus", std::to_string(d.bonus));
    if (!d.prize_cars.empty()) {
        std::string cars;
        for (const ModEventPrize& p : d.prize_cars)
            cars += (cars.empty() ? "" : ", ") + p.car + (p.paint >= 0 ? ":" + std::to_string(p.paint) : std::string());
        ini.set("event", "prize_cars", cars);
    }
    if (d.championship && !d.points.empty()) {
        std::string points;
        for (int p : d.points) points += (points.empty() ? "" : ", ") + std::to_string(p);
        ini.set("event", "points", points);
    }
    ini.set("entry", "license", license_key(d.license));
    ini.set("entry", "drivetrain", drivetrain_key(d.drivetrain));
    ini.set("entry", "aspiration", aspiration_key(d.aspiration));
    ini.set("entry", "cars", car_class_key(d.car_class));
    if (!d.allowed.empty()) {
        std::string a;
        for (const std::string& c : d.allowed) a += (a.empty() ? "" : ", ") + c;
        ini.set("entry", "allowed", a);
    }
    const ModEventLimits& l = d.limits;
    if (l.tires >= 0 && l.tires < int(std::size(kModEventTires))) ini.set("entry", "tires", kModEventTires[l.tires]);
    if (l.year_from || l.year_to)
        ini.set("entry", "years", (l.year_from ? std::to_string(l.year_from) : std::string()) + "-" + (l.year_to ? std::to_string(l.year_to) : std::string()));
    if (l.min_power) ini.set("entry", "min_power", std::to_string(l.min_power));
    if (l.max_weight) ini.set("entry", "max_weight", std::to_string(l.max_weight));
    if (l.max_length) ini.set("entry", "max_length", std::to_string(l.max_length));
    if (l.country > 0 && l.country < int(std::size(kModEventCountries))) ini.set("entry", "country", kModEventCountries[l.country]);
    ini.set("field", "opponents", format_lineup(d.field));
    for (size_t k = 0; k < d.races.size(); ++k) {
        const ModEventRace& r = d.races[k];
        const std::string sec = "race" + std::to_string(k + 1);
        ini.set(sec, "course", r.course);
        ini.set(sec, "laps", std::to_string(r.laps));
        if (const int t = l.time_limit(k); t && !r.section) ini.set(sec, "time_limit", std::to_string(t));
        if (r.section) {
            char start[32], finish[32];
            std::snprintf(start, sizeof(start), "%.7f", double(r.section_start));
            std::snprintf(finish, sizeof(finish), "%.7f", double(r.section_finish));
            ini.set(sec, "section", "true");
            ini.set(sec, "section_start", start);
            ini.set(sec, "section_finish", finish);
        }
        ini.set(sec, "skill", kSkills[std::clamp(r.skill, -1, 3) + 1]);
        if (r.start >= 0) ini.set(sec, "start", kStarts[std::clamp(r.start, -1, 1) + 1]);
        if (r.wear >= 0) ini.set(sec, "tire_wear", kWears[std::clamp(r.wear, -1, 1) + 1]);
        if (r.catch_up >= 0) ini.set(sec, "catch_up", kCatchUps[std::clamp(r.catch_up, -1, 1) + 1]);
        if (r.tire_wear_scale) ini.set(sec, "tire_wear_scale", mod_event_scale_key(r.tire_wear_scale));
        if (r.fuel_usage_scale) ini.set(sec, "fuel_usage_scale", mod_event_scale_key(r.fuel_usage_scale));
        if (r.grid > 0) ini.set(sec, "grid", kGrids[std::clamp(r.grid, 0, 1)]);
        if (r.place > 0) ini.set(sec, "place", std::to_string(r.place));
        if (r.rules) r.rules->write(ini, sec + ".");
        if (r.cars >= 0) ini.set(sec, "cars", std::to_string(r.cars));
        if (!r.opponents.empty() && !d.championship) ini.set(sec, "opponents", format_lineup(r.opponents));
    }
    for (const ModEventTune& t : d.tunes) {
        const std::string sec = "tune:" + t.name;
        ini.set(sec, "car", t.car);
        std::string parts;
        for (const std::string& p : t.parts) parts += (parts.empty() ? "" : ", ") + p;
        ini.set(sec, "parts", parts);
    }
    return ini.serialize();
}

std::string mod_event_language(std::string_view code) {
    static constexpr const char* kCodes[][2] = {{"JP", "JP"}, {"US", "US"}, {"GB", "GB"}, {"BR", "GB"}, {"FR", "FR"}, {"DE", "DE"},
                                                {"GR", "DE"}, {"IT", "IT"}, {"ES", "ES"}, {"SP", "ES"}, {"PT", "PT"}, {"KR", "KR"},
                                                {"CN", "CN"}, {"TW", "TW"}};
    std::string c(trim(code));
    for (char& ch : c) ch = char(std::toupper(static_cast<unsigned char>(ch)));
    for (const auto& [file, lang] : kCodes)
        if (c == file) return lang;
    return {};
}

const std::string& mod_event_text(const std::map<std::string, std::string>& localized, const std::string& fallback,
                                  std::string_view language) {
    if (localized.empty()) return fallback;
    const std::string lang = mod_event_language(language);
    if (lang.empty()) return fallback;
    if (const auto t = localized.find(lang); t != localized.end()) return t->second;
    if (lang == "GB" || lang == "US")
        if (const auto t = localized.find(lang == "GB" ? "US" : "GB"); t != localized.end()) return t->second;
    return fallback;
}

std::string mod_event_series(const std::string& mod, const std::string& id) {
    std::string s(1, kModEventPrefix);
    for (char c : to_lower(mod.empty() ? id : mod + "_" + id))
        s += (std::isalnum(static_cast<unsigned char>(c)) ? c : '_');
    // Long names: their start and a hash (codes stay short in saves and replays).
    constexpr size_t kMax = 40;
    if (s.size() > kMax) {
        char h[12];
        std::snprintf(h, sizeof h, "%08x", unsigned(fnv(s)));
        s = s.substr(0, kMax - 9) + "_" + h;
    }
    return s;
}

bool add_mod_event(CarDatabase& db, const ModEventDef& def, std::string* error, std::vector<std::string>* warnings) {
    auto fail = [&](std::string e) {
        if (error) *error = std::move(e);
        return false;
    };
    // What it leaves out or changes: logged, and kept for the Mods screen.
    auto warn = [&](std::string w) {
        LOG_WARN("Mod event %s: %s", def.id.c_str(), w.c_str());
        if (warnings) warnings->push_back(std::move(w));
    };
    if (!def.game.empty() && def.game != "gt3") return fail("this event is for " + def.game);
    for (const auto& race : def.races)
        if (race.rules && race.rules->refuel_dl_s) {
            warn("GT3 has tire service only. refuel_dl_s has no effect here.");
            break;
        }
    for (const auto& race : def.races)
        if (race.fuel_usage_scale) {
            warn("GT3 has no fuel use. fuel_usage_scale has no effect here.");
            break;
        }
    if (def.races.empty()) return fail("no races");
    if (def.races.size() > size_t(ModEventDef::kMaxRaces)) return fail("more than 10 races");
    const Event* base = base_event(db, def);
    if (!base) return fail("this disc has no GT Mode race to build it on");
    const Bytes tmpl(base->bytes.begin(), base->bytes.end());

    ModEvent ev;
    ev.def = def;
    ev.series = mod_event_series(def.mod, def.id);
    // Another file's codes stay its own (a save's results and a replay keep them).
    for (const ModEvent& x : db.mod_events())
        if (x.series == ev.series && !x.def.file.empty() && !def.file.empty() && x.def.file != def.file)
            return fail("its race codes (" + ev.series + ") are those of " + x.def.file + " already: rename one of the files");
    if (!def.level.empty()) warn("[event] level: this game shows no difficulty level (kept in the file)");
    // The tunes: variant records of their cars with their parts, as the disc's opponents are.
    std::map<std::string, std::string> tuned; // "tune:<name>" -> its variant's label
    for (const ModEventTune& t : ev.def.tunes) {
        const Car* car = db.car(t.car);
        if (!car) {
            warn("tune " + t.name + ": no car '" + t.car + "' here, left out");
            continue;
        }
        std::vector<std::string> left_out;
        const std::array<u64, 27> parts = *mod_event_tune_parts(db, t, &left_out);
        for (const std::string& item : left_out)
            warn("tune " + t.name + ": no part '" + item + "' for " + t.car + ", left out");
        std::string label = ev.series + "_" + to_lower(t.name);
        for (char& c : label)
            if (!std::isalnum(static_cast<unsigned char>(c)) && c != '_') c = '_';
        db.add_label(label);
        db.put_record(TableId::CarVariant, sim::exact::variant_record(db, label, t.car, parts));
        tuned["tune:" + t.name] = label;
    }
    auto to_variants = [&](std::vector<ModEventCar>& pool) {
        for (ModEventCar& c : pool)
            if (auto it = tuned.find(c.label); it != tuned.end()) c.label = it->second;
    };
    to_variants(ev.def.field);
    for (ModEventRace& r : ev.def.races) to_variants(r.opponents);
    if (!tuned.empty()) db.rebuild(); // (the pools' checks below look the variants up)

    // Cars this disc lacks drop out of the lineups (an event made with mod cars, shared without them).
    auto keep = [&](std::vector<ModEventCar>& cars, const std::string& where) {
        std::vector<ModEventCar> ok;
        for (ModEventCar& c : cars) {
            if (known_car(db, c.label)) ok.push_back(std::move(c));
            else warn(where + ": no car '" + c.label + "' here, left out");
        }
        if (ok.size() > size_t(ModEventDef::kMaxPool)) ok.resize(size_t(ModEventDef::kMaxPool));
        cars = std::move(ok);
    };
    keep(ev.def.field, "field");
    for (size_t k = 0; k < ev.def.races.size(); ++k) keep(ev.def.races[k].opponents, "race " + std::to_string(k + 1));
    {
        std::vector<ModEventPrize> prizes;
        for (ModEventPrize& p : ev.def.prize_cars) {
            if (db.car(p.car)) prizes.push_back(std::move(p));
            else warn("no prize car '" + p.car + "' here, left out");
        }
        if (prizes.size() > ev.def.prize_room()) {
            warn("single races of more than one race give one prize car, the first");
            prizes.resize(ev.def.prize_room());
        }
        ev.def.prize_cars = std::move(prizes);
    }

    // Every race must run here before any record goes in.
    for (size_t k = 0; k < ev.def.races.size(); ++k) {
        const std::string& course = ev.def.races[k].course;
        if (std::none_of(db.courses().begin(), db.courses().end(), [&](const Course& c) { return c.label == course; }))
            return fail("race " + std::to_string(k + 1) + ": no course '" + course + "' on this disc");
        if (ev.def.races[k].cars != 0 && ev.lineup(k).empty()) return fail("race " + std::to_string(k + 1) + ": no opponents");
    }

    // The regulation: the cars it names (those this disc has).
    std::string regulation;
    std::vector<std::string> allowed;
    for (const std::string& c : ev.def.allowed)
        if (db.car(c)) allowed.push_back(c);
    if (!ev.def.allowed.empty()) {
        if (allowed.empty()) return fail("none of its allowed cars is on this disc");
        const db::Table& t = db.table(TableId::Regulation);
        if (t.records.empty()) return fail("this disc has no regulations to build one on");
        Bytes reg(t.records.front().begin(), t.records.front().end());
        const size_t slots = (reg.size() - 8) / 8;
        if (allowed.size() > slots) {
            warn(std::to_string(allowed.size()) + " allowed cars, only the first " + std::to_string(slots) + " fit");
            allowed.resize(slots);
        }
        regulation = ev.series + "_reg";
        std::fill(reg.begin(), reg.end(), u8(0));
        put64(reg, 0, db::id_hash(regulation));
        for (size_t i = 0; i < allowed.size(); ++i) put64(reg, 8 + 8 * i, db::id_hash(allowed[i]));
        db.add_label(regulation);
        for (const std::string& c : allowed) db.add_label(c);
        db.put_record(TableId::Regulation, std::move(reg));
    }
    ev.def.allowed = allowed;
    {
        std::vector<std::string> left_out;
        ev.def.limits = mod_event_limits_held(ev.def.limits, kGt3LimitsHeld, &left_out);
        for (std::string& w : left_out) warn(std::move(w));
    }

    // The starts and the tire wear the races ask for, from the disc's own races: a series race's standing start
    // and an endurance race's rolling one; a race without wear and an endurance race's (every disc race with wear has
    // the same bytes, physics §8.1).
    const Event* standing = rule_source(db, [](const Event& e) { return e.label[0] == 'G' && e.bytes[kStartType] != kRollingStart && e.bytes[kStartType] != 0; });
    const Event* rolling = rule_source(db, [](const Event& e) { return e.bytes[kStartType] == kRollingStart && e.bytes[kStartSpeed] == 0; });
    const Event* worn = rule_source(db, [](const Event& e) { return e.label[0] == 'E' && e.bytes[kWear] != 0; });
    if (!worn) worn = rule_source(db, [](const Event& e) { return e.bytes[kWear] != 0; });
    const Event* unworn = rule_source(db, [](const Event& e) { return e.label[0] == 'G' && e.bytes[kWear] == 0; });

    auto hundreds = [](u32 cr) { return u16(std::min<u32>((cr + 50) / 100, 0xFFFF)); };
    const u64 none = db::id_hash("-");
    char num[8];
    if (ev.def.championship) {
        ev.champ = ev.series + "_0500";
        db.add_label(ev.champ);
    }
    for (size_t k = 0; k < ev.def.races.size(); ++k) {
        const ModEventRace& r = ev.def.races[k];
        const Course* course = nullptr;
        for (const Course& c : db.courses())
            if (c.label == r.course) course = &c;
        const std::vector<ModEventCar>& lineup = ev.lineup(k);
        std::snprintf(num, sizeof num, "_%04d", int(k) + (ev.def.championship ? 501 : 1));
        const std::string code = ev.series + num;
        Bytes b = tmpl;
        put64(b, kLabel, db::id_hash(code));
        put64(b, kCourse, db::id_hash(r.course));
        for (size_t i = 0; i < kPoolSize; ++i) {
            put64(b, kEntries + 8 * i, i < lineup.size() ? db::id_hash(lineup[i].label) : none);
            put32(b, kPaints + 4 * i, i < lineup.size() ? lineup[i].color : 0xFFFFFFFFu);
        }
        put64(b, kRegulation, regulation.empty() ? none : db::id_hash(regulation));
        // Its length: a point-to-point section runs once; a time limit's race has no laps (as the disc's 2-hour races), and
        // runs until the time is over.
        const int minutes = r.section ? 0 : ev.def.limits.time_limit(k);
        put8(b, kLaps, u8(r.section ? 1 : minutes ? 0 : std::clamp(r.laps, 1, 99)));
        put8(b, kLicense, u8(std::clamp(ev.def.license, 0, 6)));
        // The cars it draws: the player and as many opponents as it asks for (cars =, up to 31), more than the pool
        // holds too (GT3's draw repeats cars once every entry is taken: a one-make race from a pool of one); when it
        // does not say, as many as the pool has, at most five (as GT3's races); none, the player alone.
        const int n = r.cars >= 0 ? r.cars : std::min<int>(int(lineup.size()), ModEventDef::kDefaultOpponents);
        put8(b, kCars, u8(std::clamp(n, 0, ModEventDef::kMaxOpponents) + 1));
        // Dirt tires: on a dirt course (as the disc's rally races), or for `tires = dirt`.
        put8(b, kSpecial, course->surface == kSurfaceDirt || ev.def.limits.tires == kModEventTireDirt ? kDirtTires : 0);
        for (size_t p = 0; p < 6; ++p) put16(b, kPrize + 2 * p, hundreds(ev.def.prizes[p]));
        put16(b, kBonus, ev.def.championship ? hundreds(ev.def.bonus) : 0);
        put8(b, kTimeLimit, u8(minutes));
        put8(b, kLeague, 0); // (no disc league: GtMode's league checks never see it)
        put8(b, kClass, u8(std::clamp(ev.def.car_class, 0, 3)));
        put8(b, kAspiration, u8(std::clamp(ev.def.aspiration, 0, 2)));
        put8(b, kDrive, u8(std::clamp(ev.def.drivetrain, 0, 5)));
        // The opponents' driving: an arcade race's percentages for every CPU car (a game race's own).
        if (r.skill >= 0)
            if (const Event* s = db.event(mod_event_skill_event(db, r.skill, course->surface == kSurfaceDirt)); s && s->bytes.size() >= kMinSize)
                std::copy(s->bytes.begin() + kDriving, s->bytes.begin() + kDrivingEnd, b.begin() + kDriving);
        // Its start and tire wear, when it asks for them (else the base race's).
        if (r.start >= 0) {
            const Event* src = r.start == 1 ? rolling : standing;
            if (!src) warn("race " + std::to_string(k + 1) + ": this disc has no " + (r.start == 1 ? "rolling" : "standing") + " start to copy");
            copy_bytes(b, src, kStartSpeed, kStartSpeed + 1);
            copy_bytes(b, src, kCountdown, kStartType + 1);
        }
        if (r.wear == 1) copy_bytes(b, worn, kWear, kWearEnd);
        else if (r.wear == 0 && unworn) copy_bytes(b, unworn, kWear, kWearEnd);
        else if (r.wear == 0) put8(b, kWear, 0); // (a disc whose races all wear, a mod's: a maximum wear of 0 is off, physics §8.1)
        // Its catch-up: none, or the arcade Normal race's (Quick race's custom race with catch-up on); else the base race's.
        if (r.catch_up == 0) std::fill(b.begin() + std::ptrdiff_t(kBand), b.begin() + std::ptrdiff_t(kBandEnd), u8(0));
        else if (r.catch_up == 1) {
            const Event* src = db.event(mod_event_skill_event(db, 1, course->surface == kSurfaceDirt));
            if (!src || src->bytes.size() < kMinSize) warn("race " + std::to_string(k + 1) + ": this disc has no arcade Normal race to copy its catch-up from");
            else copy_bytes(b, src, kBand, kBandEnd);
        }
        db.add_label(code);
        db.put_record(TableId::Event, std::move(b));
        ev.races.push_back(code);
    }
    LOG_INFO("Mod event '%s' (%s): %zu race(s)%s, built on %s", ev.def.title.c_str(), ev.series.c_str(), ev.races.size(),
             ev.def.championship ? " as a championship" : "", base->label.c_str());
    db.add_mod_event(std::move(ev));
    return true;
}

ModEventLimits mod_event_limits_held(const ModEventLimits& l, const ModEventLimitsHeld& held, std::vector<std::string>* warnings) {
    ModEventLimits out = l;
    auto drop = [&](int& v, bool kept, const char* key, const char* what) {
        if (!v || kept) return;
        if (warnings) warnings->push_back(std::string("[entry] ") + key + ": this game has no " + what);
        v = 0;
    };
    if (out.tires > 0 && out.tires < int(std::size(kTireRules)) && !(held.tires & (1u << out.tires))) {
        if (warnings) warnings->push_back(std::string("[entry] tires: this game has no rule for ") + kTireRules[out.tires]);
        out.tires = 0;
    }
    drop(out.min_power, held.power, "min_power", "power limit");
    drop(out.max_weight, held.weight, "max_weight", "weight limit");
    drop(out.max_length, held.length, "max_length", "length limit");
    drop(out.country, held.country, "country", "country rule");
    if ((out.year_from || out.year_to) && !held.years) {
        if (warnings) warnings->push_back("[entry] years: this game has no model-year rule");
        out.year_from = out.year_to = 0;
    }
    for (size_t k = 0; k < out.time_limits.size(); ++k)
        if (int& t = out.time_limits[k]; t > held.max_time_limit) {
            if (warnings)
                warnings->push_back("[race" + std::to_string(k + 1) + "] time_limit: " + std::to_string(held.max_time_limit) +
                                    " minutes at most in this game");
            t = held.max_time_limit;
        }
    return out;
}

std::vector<std::string> mod_event_limits_summary(const ModEventLimits& l) {
    std::vector<std::string> out;
    if (l.tires > 0 && l.tires < int(std::size(kTireRules))) out.emplace_back(kTireRules[l.tires]);
    if (l.country > 0 && l.country < int(std::size(kCountryNames))) out.emplace_back(kCountryNames[l.country]);
    if (l.min_power) out.push_back(std::to_string(l.min_power) + " PS or more");
    if (l.max_weight) out.push_back(std::to_string(l.max_weight) + " kg or less");
    if (l.max_length) out.push_back(std::to_string(l.max_length) + " mm or less");
    if (l.year_from || l.year_to)
        out.push_back(l.year_from && l.year_to ? std::to_string(l.year_from) + "-" + std::to_string(l.year_to)
                      : l.year_from            ? std::to_string(l.year_from) + " or later"
                                               : "up to " + std::to_string(l.year_to));
    return out;
}

std::vector<int> mod_event_time_limit_choices(int most, int now) {
    std::vector<int> out;
    for (int m : {0, 5, 10, 15, 20, 30, 45, 60, 90, 120, 180, 240, 360, 480, 540, 720, 1440})
        if (m <= most) out.push_back(m);
    if (now > 0 && std::find(out.begin(), out.end(), now) == out.end()) out.insert(std::upper_bound(out.begin(), out.end(), now), now);
    return out;
}

std::string mod_event_time_limit_name(int minutes) {
    if (minutes <= 0) return "None (laps)";
    const int n = minutes % 60 == 0 ? minutes / 60 : minutes;
    return std::to_string(n) + (minutes % 60 == 0 ? (n == 1 ? " hour" : " hours") : (n == 1 ? " minute" : " minutes"));
}

void load_mod_event_files(CarDatabase& db, const std::vector<std::string>& files, const std::string& mod) {
    bool any = false;
    for (const std::string& f : files) {
        auto bytes = read_host_file(f);
        if (!bytes) {
            db.add_mod_car_error(f + ": cannot read");
            continue;
        }
        std::string name = f.substr(f.find_last_of('/') + 1);
        name = name.substr(0, name.size() - 4);
        std::string err;
        std::vector<std::string> warns;
        auto def = parse_mod_event(std::string_view(reinterpret_cast<const char*>(bytes->data()), bytes->size()), name, &err, &warns);
        if (def && !def->game.empty() && def->game != "gt3") continue;
        for (const std::string& w : warns) LOG_WARN("Mod event %s: %s", f.c_str(), w.c_str());
        if (def) {
            def->mod = mod;
            def->file = f;
            def->picture = mod_path(f, def->picture);
            def->icon = mod_path(f, def->icon);
        }
        if (!def || !add_mod_event(db, *def, &err, &warns)) {
            LOG_WARN("Mod event %s: %s", f.c_str(), err.c_str());
            db.add_mod_car_error(f + ": " + err);
            for (const std::string& w : warns) db.add_mod_car_warning(f + ": " + w);
            continue;
        }
        // (the Mods screen lists them under the file, as it does a car's)
        for (const std::string& w : warns) db.add_mod_car_warning(f + ": " + w);
        any = true;
    }
    if (any) db.rebuild();
}

} // namespace gt3r::data
