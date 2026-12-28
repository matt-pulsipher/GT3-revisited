#pragma once

#include "base/config.h"
#include "game/data/driver_profile.h"

#include <array>
#include <memory>
#include <string>
#include <vector>

namespace gt3r::rules {

// All indices below are zero based. Files and the public HUD use one-based entry IDs.
struct Patch {
    int speed = -1, braking = -1, edge = -1, kerbs = -1, care = -1;
    void apply(Driving& d) const;
    bool empty() const;
};
struct Competitor {
    int ballast_kg = 0, penalty_s = 0, change_at = 0;
    std::string driver, relief, category;
    Patch driving, second;
};
struct Sector {
    int number = 0, car = -1, start = 0, end = 0;
    Patch driving;
    bool covers(int index, double station) const;
};

struct Book {
    static constexpr int kCars = 32;
    int stops = 0, missed_stop_s = 60, off_track_s = 0, contact_s = 0, refuel_dl_s = 0;
    Patch driving;
    std::array<Competitor, kCars> cars;
    std::vector<Sector> sectors;
    // Canonical section names without the race number. Used by the event editor and
    // race records, so an already-started race never consults a changing mod folder.
    IniDocument source;
    Driving profile(int car, double station, int services) const;
    const std::string& driver(int car, int services) const;
    int required(int car) const;
    bool due(int car, int services, int lap, int laps) const;
    void write(IniDocument& out, const std::string& prefix) const;
};
using Options = std::shared_ptr<const Book>;

// No matching keys gives an empty pointer and no error. Recognized but malformed rules
// reject the event with a precise diagnostic instead of quietly applying only some of it.
Options read(const IniDocument& ini, const std::string& prefix, std::string& error);

// Per-entry state, stepped by the simulation even when no HUD is installed. Repeated
// contact over several steps is one incident. All time additions are whole seconds.
struct Steward {
    int stops = 0, penalties = 0;
    bool off = false, touching = false, finished = false, servicing = false;
    int contact_until_ms = -1;
    void observe(const Book& book, int car, int now_ms, bool off_track, bool contact, bool service, bool finish);
    int seconds(const Book& book, int car) const;
};

} // namespace gt3r::rules
