#include "overlay/race_feed.h"
#include "formats/json.h"

#include <algorithm>
#include <cmath>
#include <locale>
#include <sstream>

namespace gt3r::overlay {
namespace {
std::string quoted_text(const std::string& s) { return json::Value::of_string(s).dump(); }

// Nobody can still move the finished player down. A later arrival takes more time than has passed, penalties
// included, so it ranks behind a time already passed on the same laps. A car still running that is ranked ahead, or
// has as many laps as the player (it gets another at the line: timed races, a lapped player), has to arrive first.
// Online, the order follows times the other machines report at any moment.
bool position_is_final(const Race& race) {
    const auto player = std::find_if(race.standings.begin(), race.standings.end(), [](const Entry& e) { return e.player; });
    if (race.online || player == race.standings.end() || !player->finished || player->finish_time < 0 ||
        race.elapsed <= player->finish_time)
        return false;
    for (auto e = race.standings.begin(); e != race.standings.end(); ++e)
        if (e != player && !e->finished && (e < player || e->laps >= player->laps)) return false;
    return true;
}
} // namespace

void Entry::offer_shot(int camera, double start, double end, double at, double track_length) {
    if (shots.size() >= 64 || !(track_length > 0) || end <= start) return;
    // Courses can put several variants on successive laps. Include shots spanning the seam.
    const double d = at + std::ceil((start - at) / track_length) * track_length;
    if (d >= start && d < end) shots.push_back(camera);
}

// Time at the same point on the road, not distance divided by the trailing car's speed.
// Keep a moving endpoint and a bounded history at roughly 5 m spacing. Never extrapolate.
void RaceFeed::History::record(double d, double t) {
    if (!std::isfinite(d) || !std::isfinite(t)) return;
    if (!samples.empty()) {
        if (d <= samples.back().distance || t <= samples.back().time) return;
        if (d - samples.back().distance > 50 + 200 * (t - samples.back().time)) samples.clear();
        if (samples.size() > 1 && samples.back().distance - samples[samples.size() - 2].distance < 5)
            samples.pop_back();
    }
    if (samples.size() == 4096) samples.pop_front();
    samples.push_back({d, t});
}

double RaceFeed::History::crossing(double d) const {
    if (samples.empty() || d < samples.front().distance || d > samples.back().distance || !std::isfinite(d)) return -1;
    auto b = std::lower_bound(samples.begin(), samples.end(), d, [](Sample s, double x) { return s.distance < x; });
    if (b == samples.begin()) return b->time;
    const auto& a = b[-1];
    return a.time + (b->time - a.time) * ((d - a.distance) / (b->distance - a.distance));
}

void RaceFeed::observe(Race next, bool full) {
    next.position_final = position_is_final(next); // (needs every entry)
    if (!full) {
        // Filter before deriving gaps, passes or lap history. A local slot number can itself
        // reveal field size. Player position is already part of the stock driving HUD.
        std::erase_if(next.standings, [](const Entry& e) { return !e.player; });
        for (auto& e : next.standings) {
            e.id = 1;
            e.other = 0;
            e.interval = e.gap = e.gap_m = e.interval_m = -1;
        }
        next.focus = 1;
    }
    if (next.online || next.mode == Mode::Drive) next.can_direct = false;
    if (!next.can_direct) {
        next.cameras = 0;
        for (auto& e : next.standings) e.shots.clear();
    }
    // Do not manufacture overtakes or lap completions across a seek, restart or policy change.
    const bool jump = seen_ && (next.elapsed < race_.elapsed ||
        (next.mode == Mode::Replay && next.elapsed > race_.elapsed + 2));
    if (jump || next.mode != race_.mode || next.online != race_.online || full != full_ ||
        (race_.started && !next.started) || next.course != race_.course) {
        histories_.clear();
        events_.clear();
        seen_ = false;
    }
    full_ = full;
    auto post = [&](const char* type, int id = 0, int other = 0, int lap = 0, double time = -1, int section = 0) {
        if (events_.size() < 256) events_.push_back({type, next.elapsed, id, other, lap, time, section});
    };
    if (next.started && (!seen_ || !race_.started) && !jump && (next.mode != Mode::Replay || next.elapsed < 2))
        post("start");
    // All three titles have at most 32 entries. Avoid creating a map every
    // simulation tick and only compare pairs on ticks when the order changed.
    std::array<const Entry*, 33> previous{};
    const bool continuing = seen_ && race_.started && next.started;
    const bool reordered = continuing && full && !std::equal(
        next.standings.begin(), next.standings.end(), race_.standings.begin(), race_.standings.end(),
        [](const Entry& a, const Entry& b) { return a.id == b.id; });
    if (continuing)
        for (const Entry& e : race_.standings)
            if (size_t(e.id) < previous.size()) previous[size_t(e.id)] = &e;
    auto prior = [&](int id) -> const Entry* {
        if (size_t(id) < previous.size()) return previous[size_t(id)];
        if (continuing)
            for (const Entry& e : race_.standings)
                if (e.id == id) return &e;
        return nullptr;
    };
    for (size_t i = 0; i < next.standings.size(); ++i) {
        Entry& e = next.standings[i];
        if (full || !e.position) e.position = int(i + 1);
        // Derive a stop from the start of actual service. A drive-through is not a stop.
        const auto* prev = prior(e.id);
        if (e.stops < 0) e.stops = prev ? prev->stops + (!prev->servicing && e.servicing) : 0;
        if (!next.started) continue;
        History& history = histories_[e.id];
        history.record(e.distance, next.elapsed);
        if (full) {
            auto gap = [&](const Entry& ahead, double& metres, double& seconds) {
                if (&ahead == &e) {
                    metres = seconds = 0;
                    return;
                }
                if (ahead.distance >= e.distance) metres = ahead.distance - e.distance;
                if (e.finished && ahead.finished && e.finish_time >= ahead.finish_time && ahead.finish_time >= 0)
                    seconds = e.finish_time - ahead.finish_time;
                else if (!e.finished && metres >= 0) {
                    const double t = histories_.at(ahead.id).crossing(e.distance);
                    if (t >= 0 && t <= next.elapsed) seconds = next.elapsed - t;
                }
            };
            gap(next.standings.front(), e.gap_m, e.gap);
            gap(next.standings[i ? i - 1 : 0], e.interval_m, e.interval);
        }
        if (!prev) continue;
        const Entry& old = *prev;
        if (e.last_lap < 0 && e.laps == old.laps) e.last_lap = old.last_lap;
        // (the same step can be sampled twice)
        if (e.section > 0 && e.section_time >= 0 &&
            (e.section != old.section || e.section_lap != old.section_lap || e.section_time != old.section_time))
            post("section", e.id, 0, e.section_lap, e.section_time, e.section);
        if (e.laps > old.laps) {
            post("lap", e.id, 0, e.laps, e.last_lap);
            if (e.laps <= 10000) {
                history.laps.resize(size_t(e.laps), -1);
                history.laps.back() = e.last_lap;
            }
        }
        // An inversion of two continuing entries is a pass. A retirement is not.
        if (reordered && !old.finished && !e.finished) {
            for (size_t j = i + 1; j < next.standings.size(); ++j) {
                const Entry& b = next.standings[j];
                const auto* then = prior(b.id);
                if (then && !b.finished && !then->finished && then->position < old.position)
                    post("pass", e.id, b.id);
            }
        }
        if (e.contact && (!old.contact || e.other != old.other || e.contact != old.contact)) post("contact", e.id, e.other);
        if (e.off_track && !old.off_track) post("off_track", e.id);
        if (e.pit != old.pit) post(e.pit ? "pit_in" : "pit_out", e.id);
        if (e.stops > old.stops) post("service", e.id);
        if (e.driver != old.driver && !e.driver.empty()) post("driver_change", e.id);
        if (e.penalty > old.penalty) post("penalty", e.id);
        if (e.finished && !old.finished) post("finish", e.id);
    }
    race_ = std::move(next);
    seen_ = true;
}

std::string RaceFeed::summary() const {
    std::ostringstream out;
    out.imbue(std::locale::classic());
    out.precision(12);
    out << "{\"version\":1,\"course\":" << quoted_text(race_.course) << ",\"elapsed\":" << race_.elapsed << ",\"results\":[";
    for (const Entry& e : race_.standings) {
        if (&e != &race_.standings.front()) out << ',';
        out << "\n{\"id\":" << e.id << ",\"position\":" << e.position << ",\"label\":" << quoted_text(e.label)
            << ",\"name\":" << quoted_text(e.name) << ",\"driver\":" << quoted_text(e.driver)
            << ",\"class\":" << quoted_text(e.category) << ",\"ballast_kg\":" << e.ballast
            << ",\"penalty_s\":" << e.penalty << ",\"required_stops\":" << e.required_stops
            << ",\"player\":" << (e.player ? "true" : "false") << ",\"finished\":" << (e.finished ? "true" : "false");
        if (e.finish_time >= 0) out << ",\"finish_time\":" << e.finish_time;
        if (e.best_lap >= 0) out << ",\"best_lap\":" << e.best_lap;
        out << ",\"laps\":" << e.laps << ",\"stops\":" << e.stops << ",\"lap_times\":[";
        if (const auto h = histories_.find(e.id); h != histories_.end()) {
            for (size_t i = 0; i < h->second.laps.size(); ++i) {
                if (i) out << ',';
                if (h->second.laps[i] >= 0) out << h->second.laps[i];
                else out << "null";
            }
        }
        out << "]}";
    }
    out << "]}\n";
    return out.str();
}

} // namespace gt3r::overlay
