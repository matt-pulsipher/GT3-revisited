#pragma once

#include <array>
#include <deque>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::overlay {

// The games supply native order and stable one-based entry numbers. Negative times, empty
// strings and unset optionals mean "not recorded", particularly in state-only replays.
enum class Mode { Drive, Watch, Replay };
struct Entry {
    int id = 0, position = 0, laps = 0;
    std::string label, name, category, driver;
    bool player = false, finished = false, pit = false, off_track = false;
    bool servicing = false;
    int required_stops = 0, penalty = 0, ballast = 0;
    int stops = 0, contact = 0, other = 0; // 0 none, 1 scenery, 2 vehicle, other = entry if known
    double speed = 0, distance = 0; // m/s, unwrapped metres from start
    double lap_time = -1, last_lap = -1, best_lap = -1, finish_time = -1;
    std::optional<float> fuel, capacity;
    std::array<float, 4> tires{-1, -1, -1, -1}; // remaining, 0..1, FL FR RL RR or front rear
    std::string front, rear;
    double gap = -1, interval = -1, gap_m = -1, interval_m = -1;
    std::vector<int> shots; // one-based course camera records which cover this car
    // The split point the game timed this car through in this very sample (0 none), the lap it was on, its time there.
    int section = 0, section_lap = 0;
    double section_time = -1;
    void offer_shot(int camera, double start, double end, double at, double track_length);
};
// What the player is driving and what its rules ask of them, as the stock display knows it.
struct Session {
    const char* kind = "unknown"; // see docs/OVERLAYS.md, f.session
    std::array<double, 3> targets{-1, -1, -1}; // gold, silver, bronze, seconds
    int cones = -1, cones_total = 0;           // knocked down so far, asked for (0: the test counts none)
    int sections = 0;                          // timed parts of a lap (0: no section times here)
    bool wrong_way = false;                    // the wrong-way sign is up
    int penalty_left = -1;                     // seconds still to serve (-1: the game has no such penalty)
};
struct Race {
    Mode mode = Mode::Drive;
    bool online = false, started = false, complete = false;
    std::string course;
    double elapsed = 0, length = 0, time_limit = 0; // seconds, metres, seconds (0 without a timed finish)
    int laps = 0, focus = 0;
    bool can_direct = false;
    int cameras = 0;
    bool position_final = false; // (set by the feed: the finished player cannot move down any more)
    std::vector<Entry> standings;
    Session session;
};
struct Event {
    const char* type;
    double time;
    int id = 0, other = 0, lap = 0;
    double lap_time = -1;
    int section = 0;
};
struct Cut {
    int id = 0, camera = 0; // zero camera selects the game's director
};

enum Layer : unsigned { Order = 1, Timing = 2, Map = 4, Meters = 8, Lap = 16 };

class RaceFeed {
public:
    // Samples can be more frequent than draws. Drain events once, after all scripts have run.
    void observe(Race next, bool full);
    void consume() { events_.clear(); }
    const Race& race() const { return race_; }
    const std::vector<Event>& events() const { return events_; }
    bool full() const { return full_; }
    std::string summary() const;

private:
    struct Sample { double distance, time; };
    struct History {
        std::deque<Sample> samples;
        std::vector<double> laps;
        void record(double distance, double time);
        double crossing(double distance) const;
    };
    std::map<int, History> histories_;
    Race race_;
    bool full_ = false, seen_ = false;
    std::vector<Event> events_;
};

} // namespace gt3r::overlay
