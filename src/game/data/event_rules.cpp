#include "game/data/event_rules.h"

#include <algorithm>
#include <charconv>
#include <set>

namespace gt3r::rules {

void Patch::apply(Driving& d) const {
    if (speed >= 0) d.speed = speed;
    if (braking >= 0) d.braking = braking;
    if (edge >= 0) d.edge = edge;
    if (kerbs >= 0) d.kerbs = kerbs;
    if (care >= 0) d.care = care;
}

bool Patch::empty() const { return speed < 0 && braking < 0 && edge < 0 && kerbs < 0 && care < 0; }

bool Sector::covers(int index, double station) const {
    if (car >= 0 && index != car) return false;
    if (start < end) return station >= start && station < end;
    return station >= start || station < end;
}

Driving Book::profile(int car, double station, int services) const {
    Driving out;
    driving.apply(out);
    if (car < 0 || car >= kCars) return out;
    const auto& c = cars[size_t(car)];
    c.driving.apply(out);
    if (c.change_at && services >= c.change_at) c.second.apply(out);
    for (const auto& sector : sectors)
        if (sector.covers(car, station)) sector.driving.apply(out);
    return out;
}

const std::string& Book::driver(int car, int services) const {
    const auto& c = cars.at(size_t(car));
    return c.change_at && services >= c.change_at ? c.relief : c.driver;
}

int Book::required(int car) const { return std::max(stops, cars.at(size_t(car)).change_at); }

bool Book::due(int car, int services, int lap, int laps) const {
    const int count = required(car);
    // Spread the stops over the race, with the last chance one lap before the finish.
    if (services >= count || laps < 2 || lap < 1 || lap >= laps) return false;
    return lap >= std::max(1, (services + 1) * laps / (count + 1));
}

void Book::write(IniDocument& out, const std::string& prefix) const {
    for (const auto& section : source.sections())
        for (const auto& [key, value] : section.entries) out.set(prefix + section.name, key, value);
}

namespace {
bool integer(std::string_view s, int lo, int hi, int& n) {
    const char* end = s.data() + s.size();
    auto [p, ec] = std::from_chars(s.data(), end, n);
    return ec == std::errc{} && p == end && n >= lo && n <= hi;
}

bool label(const std::string& s) {
    return !s.empty() && s.size() <= 64 &&
           std::none_of(s.begin(), s.end(), [](unsigned char c) { return c < 32 || c == 127; });
}
} // namespace

Options read(const IniDocument& ini, const std::string& prefix, std::string& error) {
    error.clear();
    std::shared_ptr<Book> b;
    for (const auto& section : ini.sections()) {
        if (!section.name.starts_with(prefix)) continue;
        const auto name = std::string_view(section.name).substr(prefix.size());
        if (name != "rules" && !name.starts_with("car") && !name.starts_with("corner")) continue;
        if (!b) b = std::make_shared<Book>();
        auto fail = [&](const std::string& message) -> Options {
            error = "[" + section.name + "] " + message;
            return {};
        };
        Patch* patch = &b->driving;
        Competitor* car = nullptr;
        Sector* zone = nullptr;
        int n = 0;
        if (name.starts_with("car")) {
            if (!integer(name.substr(3), 1, Book::kCars, n) || name[3] == '0') return fail("Use car1 through car32.");
            car = &b->cars[size_t(n - 1)];
            patch = &car->driving;
        } else if (name.starts_with("corner")) {
            if (!integer(name.substr(6), 1, 256, n) || name[6] == '0') return fail("Use corner1 through corner256.");
            zone = &b->sectors.emplace_back();
            zone->number = n;
            patch = &zone->driving;
        }

        std::set<std::string> keys;
        for (const auto& [key, raw] : section.entries) {
            if (!keys.insert(key).second) return fail("Repeated key " + key);
            const auto end = raw.find_first_of("#;");
            const std::string value(trim(end != raw.npos && end && raw[end - 1] == ' ' ? std::string_view(raw).substr(0, end) : raw));
            bool ok = false;
            auto read_number = [&](int& v, int lo, int hi) {
                ok = integer(value, lo, hi, v);
                if (!ok) error = key + " must be an integer from " + std::to_string(lo) + " to " + std::to_string(hi);
            };
            auto read_name = [&](std::string& v) {
                ok = label(value);
                if (ok) v = value;
                else error = key + " needs a name of 1 to 64 bytes";
            };
            if (name == "rules" && key == "mandatory_stops") read_number(b->stops, 0, 8);
            else if (name == "rules" && key == "missed_stop_s") read_number(b->missed_stop_s, 1, 3600);
            else if (name == "rules" && key == "off_track_s") read_number(b->off_track_s, 0, 300);
            else if (name == "rules" && key == "contact_s") read_number(b->contact_s, 0, 300);
            else if (name == "rules" && key == "refuel_dl_s") read_number(b->refuel_dl_s, 1, 255);
            else if (car && key == "ballast_kg") read_number(car->ballast_kg, 0, 200);
            else if (car && key == "penalty_s") read_number(car->penalty_s, 0, 3600);
            else if (car && key == "driver") read_name(car->driver);
            else if (car && key == "class") read_name(car->category);
            else if (car && key == "relief") read_name(car->relief);
            else if (car && key == "change_at") read_number(car->change_at, 1, 8);
            else if (zone && key == "from_m") read_number(zone->start, 0, 1000000);
            else if (zone && key == "to_m") read_number(zone->end, 0, 1000000);
            else if (zone && key == "car") {
                read_number(zone->car, 1, Book::kCars);
                if (ok) --zone->car;
            } else {
                auto part = std::string_view(key);
                Patch* p = patch;
                if (car && part.starts_with("relief_")) p = &car->second, part.remove_prefix(7);
                if (part == "speed_pct") read_number(p->speed, 50, 150);
                else if (part == "brake_pct") read_number(p->braking, 50, 150);
                else if (part == "edge_cm") read_number(p->edge, 0, 300);
                else if (part == "kerb_pct") read_number(p->kerbs, 0, 100);
                else if (part == "care_pct") read_number(p->care, 0, 200);
                else return fail("Unknown rule " + key);
            }
            if (!ok) return fail(error);
            b->source.set(name, key, value);
        }
        if (zone && (!keys.contains("from_m") || !keys.contains("to_m") || zone->start == zone->end || patch->empty()))
            return fail("A corner needs different from_m and to_m and at least one driving setting.");
        if (car && ((!car->relief.empty() || !car->second.empty() || car->change_at) &&
                    (car->driver.empty() || car->relief.empty() || !car->change_at)))
            return fail("A driver change needs driver, relief and change_at.");
    }
    if (!b || b->source.sections().empty()) return {};
    std::sort(b->sectors.begin(), b->sectors.end(), [](const auto& a, const auto& z) { return a.number < z.number; });
    return b;
}

void Steward::observe(const Book& book, int car, int now_ms, bool off_track, bool contact, bool service, bool finish) {
    if (finished) return;
    if (service && !servicing) ++stops;
    if (off_track && !off && !service) penalties += book.off_track_s;
    if (contact && !touching && now_ms >= contact_until_ms) {
        penalties += book.contact_s;
        contact_until_ms = now_ms + 1000;
    }
    servicing = service;
    off = off_track;
    touching = contact;
    if (finish) {
        penalties += std::max(0, book.required(car) - stops) * book.missed_stop_s;
        finished = true;
    }
    penalties = std::min(penalties, 86400);
}

int Steward::seconds(const Book& book, int car) const {
    return penalties + book.cars.at(size_t(car)).penalty_s;
}

} // namespace gt3r::rules
