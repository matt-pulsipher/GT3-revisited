#include "race/suspend_gt_mode.h"

#include "base/file.h"
#include "base/sha256.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>
#include <map>
#include <set>
#include <sstream>

namespace gt3r::race::suspend {

namespace xs = sim::exact::suspend;

namespace {

u32 float_bits(float v) {
    u32 out;
    std::memcpy(&out, &v, 4);
    return out;
}
float bits_float(u32 v) {
    float out;
    std::memcpy(&out, &v, 4);
    return out;
}
u64 double_bits(double v) {
    u64 out;
    std::memcpy(&out, &v, 8);
    return out;
}

std::vector<s32> settings_values(const sim::CarSettings& s) {
    std::vector<s32> out;
    for (int v : s.gears) out.push_back(v);
    out.insert(out.end(), {s.final_drive, s.gear_slider, s.front_torque, s.brake_front, s.brake_rear,
                           s.downforce_front, s.downforce_rear});
    for (int v : s.turbo) out.push_back(v);
    for (const auto* a : {&s.camber, &s.ride_height, &s.toe, &s.spring, &s.motion_ratio})
        for (int v : *a) out.push_back(v);
    for (int v : s.damper) out.push_back(v);
    for (int v : s.arb) out.push_back(v);
    for (int v : s.lsd) out.push_back(v);
    out.push_back(s.tcs);
    for (int v : s.ascc) out.push_back(v);
    return out;
}

bool assign_settings(sim::CarSettings& s, const std::vector<s32>& v) {
    size_t at = 0;
    auto take = [&](int& x) {
        if (at >= v.size()) return false;
        x = v[at++];
        return true;
    };
    for (int& x : s.gears) if (!take(x)) return false;
    for (int* x : {&s.final_drive, &s.gear_slider, &s.front_torque, &s.brake_front, &s.brake_rear,
                   &s.downforce_front, &s.downforce_rear}) if (!take(*x)) return false;
    for (int& x : s.turbo) if (!take(x)) return false;
    for (auto* a : {&s.camber, &s.ride_height, &s.toe, &s.spring, &s.motion_ratio})
        for (int& x : *a) if (!take(x)) return false;
    for (int& x : s.damper) if (!take(x)) return false;
    for (int& x : s.arb) if (!take(x)) return false;
    for (int& x : s.lsd) if (!take(x)) return false;
    if (!take(s.tcs)) return false;
    for (int& x : s.ascc) if (!take(x)) return false;
    return at == v.size();
}

std::vector<std::string> lines_of(const std::string& text) {
    std::istringstream in(text);
    std::vector<std::string> out;
    for (std::string line; std::getline(in, line);) out.push_back(line);
    return out;
}

std::string key_of(std::string line) {
    size_t at = line.find_first_not_of(" \t");
    if (at == std::string::npos) return {};
    line.erase(0, at);
    return line.substr(0, line.find_first_of(" \t"));
}

std::string second_token(const std::string& line) {
    std::istringstream in(line);
    std::string a, b;
    in >> a >> b;
    return b;
}

std::string esc(const std::string& s) {
    if (s.empty()) return "-";
    std::string o;
    for (char c : s) {
        if (c == ' ' || c == '%' || c == '\n' || c == '\r' || c == '\t' || u8(c) >= 0x80) {
            char b[4];
            std::snprintf(b, sizeof b, "%%%02X", unsigned(u8(c)));
            o += b;
        } else o.push_back(c);
    }
    return o == "-" ? "%2D" : o;
}

int scalar_int(const std::vector<std::string>& lines, const std::string& key, int fallback) {
    for (const std::string& line : lines)
        if (key_of(line) == key) return std::atoi(line.c_str() + key.size());
    return fallback;
}

bool car_group_key(const std::string& key) {
    return key == "car" || key == "parts" || key == "owned" || key == "settings" || key == "ref_final" || key == "cond";
}

// zero-based car group start/end (end one past the last continuation) in canonical text lines.
bool find_car_group(const std::vector<std::string>& lines, int index, size_t& begin, size_t& end) {
    int car = -1;
    for (size_t i = 1; i < lines.size(); ++i) {
        if (key_of(lines[i]) == "car") {
            ++car;
            if (car == index) {
                begin = i;
                end = i + 1;
                while (end < lines.size() && car_group_key(key_of(lines[end])) && key_of(lines[end]) != "car") ++end;
                return true;
            }
        }
    }
    return false;
}

void capture_group(const std::vector<std::string>& live, int ride, std::vector<std::string>& out) {
    size_t b = 0, e = 0;
    if (!find_car_group(live, ride, b, e)) return;
    for (size_t i = b; i < e; ++i) out.push_back("C " + live[i]);
}

std::vector<std::string> ranking_keys_for(const menu::flow::GameRequest& r) {
    std::vector<std::string> out;
    if (r.mode == "go_license") out.push_back("lic:" + r.race_code);
    if (r.mode == "go_free_run" && !r.course.empty()) out.push_back("ct:" + r.course);
    return out;
}

std::vector<int> license_slots_for(const menu::flow::GameRequest& r) {
    if (r.mode != "go_license") return {};
    const int lic = game::GtMode::license_index_of(r.race_code);
    const int test = r.race_code.size() >= 7 ? r.race_code[6] - '1' : -1;
    if (lic < 0 || test < 0 || test >= game::kTestsPerLicense) return {};
    return {lic * game::kTestsPerLicense + test};
}

bool hash_equal(const std::array<u8, 32>& a, const std::array<u8, 32>& b) { return a == b; }

std::array<u8, 32> text_sha256(const std::string& text) {
    return sha256(ByteSpan(reinterpret_cast<const u8*>(text.data()), text.size()));
}

// The garage cars the race has to find as they were: the one it is driven with, and GT Mode's at the suspend (its records
// are in the delta).
std::vector<int> career_cars(const xs::LaunchMetadata& launch) {
    std::vector<int> out;
    if (launch.garage_car >= 0) out.push_back(launch.garage_car);
    for (const std::string& row : launch.career_delta_lines)
        if (row.rfind("S ride ", 0) == 0) out.push_back(std::atoi(row.c_str() + 7));
    return out;
}

// The part of a saved game a suspended race depends on. Left out is what the arcade moves on by itself: its progress and
// cups, its records, the mileage of the other garage cars, the name typed for a record; and the random number, which the
// delta puts back. What a race's own delta replaces is never left out, so a resume undoes nothing.
std::array<u8, 32> career_sha256(const xs::LaunchMetadata& launch, const std::string& text) {
    static const std::set<std::string> kArcade = {"rng",     "arcade",   "abest",  "atrank", "trophies",
                                                  "endings", "distance", "player", "fcomment"};
    const std::vector<int> cars = career_cars(launch);
    const std::vector<std::string> own = ranking_keys_for(request_from_launch_metadata(launch));
    std::string out;
    int car = -1;
    for (const std::string& line : lines_of(text)) {
        const std::string key = key_of(line);
        if (key == "car") ++car;
        if (kArcade.count(key)) continue;
        if (key == "cond" && std::find(cars.begin(), cars.end(), car) == cars.end()) continue;
        if (key == "rank") {
            const std::string name = second_token(line);
            const bool arcade = name.rfind("at:", 0) == 0 || name.rfind("ct:", 0) == 0;
            if (arcade && std::none_of(own.begin(), own.end(), [&](const std::string& k) { return esc(k) == name; })) continue;
        }
        out += line + "\n";
    }
    return text_sha256(out);
}

// As it was saved at the suspend, or as it was in memory then (an arcade race since has saved that).
bool career_matches(const xs::LaunchMetadata& launch, const std::string& text) {
    const std::array<u8, 32> now = career_sha256(launch, text);
    return hash_equal(now, launch.base_save_state_sha256) || hash_equal(now, launch.capture_live_state_sha256);
}

std::string differing_record_keys(const std::string& a_text, const std::string& b_text) {
    auto by_key = [](const std::string& text) {
        std::map<std::string, std::vector<std::string>> out;
        for (const std::string& line : lines_of(text)) out[key_of(line)].push_back(line);
        return out;
    };
    const std::map<std::string, std::vector<std::string>> a = by_key(a_text), b = by_key(b_text);
    std::string out;
    auto note = [&](const std::string& key) {
        if (!out.empty()) out += ",";
        out += key.empty() ? "?" : key;
    };
    for (const auto& [key, rows] : a)
        if (auto it = b.find(key); it == b.end() || it->second != rows) note(key);
    for (const auto& [key, rows] : b)
        if (!a.count(key)) note(key);
    return out;
}

} // namespace

bool career_launch(const menu::flow::GameRequest& r) {
    if (r.practice) return false;
    return r.mode.rfind("go_", 0) == 0 || r.garage_car >= 0;
}

bool career_unchanged(const xs::LaunchMetadata& launch, const game::GameState& saved) {
    return !launch.base_save_existed || career_matches(launch, game::save_to_text(saved));
}

bool moves_career_on(const xs::LaunchMetadata& launch, const menu::flow::GameRequest& r) {
    if (!launch.base_save_existed || r.practice) return false;
    if (r.mode.rfind("go_", 0) == 0) return true;
    const std::vector<int> cars = career_cars(launch);
    if (r.garage_car >= 0 && std::find(cars.begin(), cars.end(), r.garage_car) != cars.end()) return true;
    return launch.mode == "go_free_run" && r.mode == "free_run" && r.course == launch.course; // (one ranking for both)
}

xs::LaunchMetadata launch_metadata_from_request(const menu::flow::GameRequest& r, const ShellState& shell) {
    xs::LaunchMetadata v;
    v.mode = r.mode, v.race_code = r.race_code, v.event = r.event, v.course = r.course, v.car = r.car, v.car_class = r.car_class, v.page = r.page;
    v.practice = r.practice ? 1 : 0;
    v.phase = shell.pre_race_free_practice ? 1 : 0;
    v.resume_set = r.menu_return_set, v.resume_page = r.menu_return_page, v.resume_focus = r.menu_return_focus;
    v.difficulty = r.difficulty, v.time_limit_s = r.time_limit_s, v.transmission = r.transmission;
    v.tire_mode = r.tire_mode, v.assist = r.assist, v.lead_car = r.lead_car ? 1 : 0;
    v.racing_gearbox = r.racing_gearbox ? 1 : 0;
    v.car_condition = r.car_condition ? 1 : 0;
    v.car_odometer = r.car_odometer, v.car_wear_bits = float_bits(r.car_wear_m), v.car_oil_bits = float_bits(r.car_oil_m);
    v.garage_car = r.garage_car;
    if (r.car_parts) {
        v.car_parts_present = 1;
        v.car_parts = *r.car_parts;
    }
    if (r.car_settings) {
        v.car_settings_present = 1;
        v.car_settings = settings_values(*r.car_settings);
    }
    v.car_model = r.car_model, v.car_wheel = r.car_wheel, v.car_color = r.car_color;
    v.opponents = r.opponents, v.opponent_paints = r.opponent_paints, v.opponent_skills = r.opponent_skills;
    v.tires = r.tires, v.opponent_tires = r.opponent_tires;
    v.no_rubber_band = r.no_rubber_band, v.grid_by_power = r.grid_by_power, v.listed_grid = r.listed_grid;
    v.big_field = r.big_field, v.laps = r.laps, v.player_slot = r.player_slot;
    v.expert_laps_x = r.expert_laps_x, v.expert_wear_x = r.expert_wear_x, v.expert_opponents = r.expert_opponents;
    v.expert_catch_up = r.expert_catch_up, v.expert_shuffle_grid = r.expert_shuffle_grid;
    v.champ_round = r.champ_round, v.champ_rounds = r.champ_rounds, v.champ_last = r.champ_last;
    v.champ_points = r.champ_points, v.champ_table = r.champ_table;
    v.practice_best = shell.practice_best, v.practice_entry_best = shell.practice_entry_best;
    v.practice_grid = shell.practice_grid;
    v.license_best_valid = shell.license_best_valid, v.license_best_medal = shell.license_best_medal;
    v.license_best_time_bits = double_bits(shell.license_best_time);
    if (shell.shuffle_grid_seed) v.shuffle_grid_seed_valid = 1, v.shuffle_grid_seed = *shell.shuffle_grid_seed;
    v.run_recorded = shell.run_recorded, v.any_run_recorded = shell.any_run_recorded;
    v.field_opponents = shell.field_opponents, v.field_colors = shell.field_colors;
    v.run_odometer = shell.run_condition.odometer;
    v.run_wear_bits = float_bits(shell.run_condition.wear_m), v.run_oil_bits = float_bits(shell.run_condition.oil_m);
    for (double t : shell.lap_times) v.laps_ms.push_back(u32(std::llround(std::max(0.0, t) * 1000.0)));
    v.lap_begin_step = shell.lap_begin_step, v.lap_steps = shell.lap_steps;
    v.best_lap_begin = shell.best_lap_begin, v.best_lap_end = shell.best_lap_end;
    v.clock_bits = double_bits(shell.clock), v.license_start_bits = double_bits(shell.license_start);
    v.flying_go_bits = double_bits(shell.flying_go), v.trip_bits = double_bits(shell.trip_m);
    v.top_speed_bits = float_bits(shell.top_speed_kmh), v.hud_top_speed_bits = float_bits(shell.hud_top_kmh);
    for (double m : shell.opponent_trips_m) v.opponent_trips_m.push_back(u32(std::clamp(m, 0.0, 4.0e9)));
    v.best_run_time_bits = double_bits(shell.best_run_time), v.ghost_time_bits = double_bits(shell.ghost_time);
    v.session_best_ms = shell.session_best_ms;
    return v;
}

ShellState shell_from_launch_metadata(const xs::LaunchMetadata& v) {
    ShellState s;
    s.pre_race_free_practice = v.phase == 1;
    s.practice_best = v.practice_best, s.practice_entry_best = v.practice_entry_best, s.practice_grid = v.practice_grid;
    s.license_best_valid = v.license_best_valid != 0, s.license_best_medal = v.license_best_medal;
    std::memcpy(&s.license_best_time, &v.license_best_time_bits, sizeof s.license_best_time);
    if (v.shuffle_grid_seed_valid) s.shuffle_grid_seed = v.shuffle_grid_seed;
    s.run_recorded = v.run_recorded != 0, s.any_run_recorded = v.any_run_recorded != 0;
    s.field_opponents = v.field_opponents, s.field_colors = v.field_colors;
    s.run_condition = {v.run_odometer, bits_float(v.run_wear_bits), bits_float(v.run_oil_bits)};
    for (u32 ms : v.laps_ms) s.lap_times.push_back(double(ms) / 1000.0);
    s.lap_begin_step = v.lap_begin_step, s.lap_steps = v.lap_steps;
    s.best_lap_begin = v.best_lap_begin, s.best_lap_end = v.best_lap_end;
    s.clock = std::bit_cast<double>(v.clock_bits), s.license_start = std::bit_cast<double>(v.license_start_bits);
    s.flying_go = std::bit_cast<double>(v.flying_go_bits), s.trip_m = std::bit_cast<double>(v.trip_bits);
    s.top_speed_kmh = bits_float(v.top_speed_bits), s.hud_top_kmh = bits_float(v.hud_top_speed_bits);
    s.opponent_trips_m.assign(v.opponent_trips_m.begin(), v.opponent_trips_m.end());
    s.best_run_time = std::bit_cast<double>(v.best_run_time_bits), s.ghost_time = std::bit_cast<double>(v.ghost_time_bits);
    s.session_best_ms = v.session_best_ms;
    return s;
}

menu::flow::GameRequest request_from_launch_metadata(const xs::LaunchMetadata& v) {
    menu::flow::GameRequest r;
    r.kind = menu::flow::GameRequest::Kind::StartRace;
    r.mode = v.mode, r.race_code = v.race_code, r.event = v.event, r.course = v.course, r.car = v.car, r.car_class = v.car_class, r.page = v.page;
    r.practice = v.practice != 0;
    r.menu_return_set = v.resume_set, r.menu_return_page = v.resume_page, r.menu_return_focus = v.resume_focus;
    r.difficulty = v.difficulty, r.time_limit_s = v.time_limit_s, r.transmission = v.transmission;
    r.tire_mode = v.tire_mode, r.assist = v.assist, r.lead_car = v.lead_car != 0;
    r.racing_gearbox = v.racing_gearbox != 0;
    r.car_condition = v.car_condition != 0;
    r.car_odometer = v.car_odometer, r.car_wear_m = bits_float(v.car_wear_bits), r.car_oil_m = bits_float(v.car_oil_bits);
    r.garage_car = v.garage_car;
    if (v.car_parts_present) r.car_parts = v.car_parts;
    if (v.car_settings_present) {
        sim::CarSettings st;
        if (assign_settings(st, v.car_settings)) r.car_settings = st;
    }
    r.car_model = v.car_model, r.car_wheel = v.car_wheel, r.car_color = v.car_color;
    r.opponents = v.opponents, r.opponent_paints = v.opponent_paints, r.opponent_skills = v.opponent_skills;
    r.tires = v.tires, r.opponent_tires = v.opponent_tires;
    r.no_rubber_band = v.no_rubber_band != 0, r.grid_by_power = v.grid_by_power != 0, r.listed_grid = v.listed_grid != 0;
    r.big_field = v.big_field != 0, r.laps = v.laps, r.player_slot = v.player_slot;
    r.expert_laps_x = v.expert_laps_x, r.expert_wear_x = v.expert_wear_x, r.expert_opponents = v.expert_opponents;
    r.expert_catch_up = v.expert_catch_up != 0, r.expert_shuffle_grid = v.expert_shuffle_grid != 0;
    r.champ_round = v.champ_round, r.champ_rounds = v.champ_rounds, r.champ_last = v.champ_last != 0;
    r.champ_points = v.champ_points, r.champ_table = v.champ_table;
    return r;
}

std::vector<std::string> capture_career_delta(const std::string& base_text, const std::string& live_text,
                                               int ride, const std::vector<std::string>& ranking_keys,
                                               const std::vector<int>& license_slots) {
    // The patch is the live values of the scoped records; reconstruction proves sufficiency.
    const std::vector<std::string> live = lines_of(live_text), base = lines_of(base_text);
    std::vector<std::string> out;
    for (const char* key : {"day", "rng", "ride", "player", "expert"})
        for (const std::string& line : live)
            if (key_of(line) == key) {
                // (The player's name only when it was new: one typed in the arcade since then stays.)
                if (key != std::string_view("player") || std::find(base.begin(), base.end(), line) == base.end())
                    out.push_back(std::string("S ") + line);
                break;
            }
    bool champ = false;
    for (const std::string& line : live)
        if (key_of(line) == "champ") {
            out.push_back("H " + line);
            champ = true;
            break;
        }
    if (!champ) out.push_back("H -");
    capture_group(live, ride, out);
    for (int slot : license_slots) {
        bool present = false;
        for (const std::string& line : live)
            if (key_of(line) == "license") {
                std::istringstream ls(line);
                std::string k;
                int lic = -1, test = -1;
                ls >> k >> lic >> test;
                if (lic * game::kTestsPerLicense + test == slot) {
                    out.push_back("L " + line);
                    present = true;
                }
            }
        // Licence medals are written to the disk save as soon as the run finishes, while the live
        // state is still recorded by the result pipeline. An explicit absence lets reconstruction
        // back that immediate disk fact out of the temporary in-memory state without touching disk.
        if (!present) out.push_back("L - " + std::to_string(slot / game::kTestsPerLicense) + " " +
                                    std::to_string(slot % game::kTestsPerLicense));
    }
    for (const std::string& key : ranking_keys) {
        const std::string escaped = esc(key);
        for (const std::string& line : live)
            if (key_of(line) == "rank" && second_token(line) == escaped) out.push_back("R " + line);
        out.push_back("K " + escaped); // removal key, after its rows; empty rows are meaningful too
    }
    return out;
}

std::string apply_career_delta(const std::string& base_text, const std::vector<std::string>& delta_lines) {
    std::vector<std::string> lines = lines_of(base_text);
    std::vector<std::string> scalars, car, licenses, ranks, removal_keys;
    std::string champ;
    bool clear_champ = false;
    for (const std::string& d : delta_lines) {
        if (d.size() < 2) continue;
        const std::string body = d.substr(2);
        switch (d[0]) {
        case 'S': scalars.push_back(body); break;
        case 'H': champ = body == "-" ? std::string() : body; clear_champ = body == "-"; break;
        case 'C': car.push_back(body); break;
        case 'L': licenses.push_back(body); break;
        case 'R': ranks.push_back(body); break;
        case 'K': removal_keys.push_back(body); break;
        default: throw FormatError("unknown career delta row kind");
        }
    }
    const int ride = [&] {
        for (const std::string& s : scalars)
            if (key_of(s) == "ride") return scalar_int({s}, "ride", -1);
        return -1;
    }();
    std::vector<std::string> out;
    if (!lines.empty()) out.push_back(lines.front());
    size_t car_begin = 0, car_end = 0;
    const bool found_car = ride >= 0 && !car.empty() && find_car_group(lines, ride, car_begin, car_end);
    // A car bought or won during the race visit enters the garage newest-first. Its serial tells a
    // modification of the car already at that index apart from an insertion that shifts the older cars.
    const bool replace_car = found_car && !car.empty() && second_token(lines[car_begin]) == second_token(car.front());
    const bool insert_car = !car.empty() && ((found_car && !replace_car) || (!found_car && ride >= 0));
    const size_t insert_at = found_car ? car_begin : lines.size() - 1; // before the old index, or last before end
    for (size_t i = 1; i < lines.size(); ++i) {
        const std::string key = key_of(lines[i]);
        if (insert_car && i == insert_at) out.insert(out.end(), car.begin(), car.end());
        if (replace_car && i >= car_begin && i < car_end) {
            if (i == car_begin) out.insert(out.end(), car.begin(), car.end());
            continue;
        }
        if (key == "champ" || key == "expert") continue;
        bool drop_rank = false;
        if (key == "rank") {
            const std::string rk = second_token(lines[i]);
            drop_rank = std::find(removal_keys.begin(), removal_keys.end(), rk) != removal_keys.end();
        }
        if (drop_rank) continue;
        bool scalar = false;
        for (const std::string& s : scalars)
            if (key_of(s) == key) {
                out.push_back(s);
                scalar = true;
                break;
            }
        if (!scalar && key != "end") out.push_back(lines[i]);
    }
    for (const std::string& s : scalars) {
        const std::string key = key_of(s);
        if (std::none_of(out.begin(), out.end(), [&](const std::string& x) { return key_of(x) == key; })) out.push_back(s);
    }
    std::vector<std::string> license_rows;
    for (const std::string& x : licenses) {
        int lic = -1, test = -1;
        std::istringstream ls(x);
        std::string k;
        ls >> k;
        if (k == "-") {
            ls >> lic >> test;
        } else {
            ls >> lic >> test;
            license_rows.push_back(x);
        }
        if (lic < 0 || test < 0) throw FormatError("bad career delta license row");
        out.erase(std::remove_if(out.begin(), out.end(), [&](const std::string& line) {
                      if (key_of(line) != "license") return false;
                      int a = -1, b = -1;
                      std::istringstream q(line);
                      std::string kk;
                      q >> kk >> a >> b;
                      return a == lic && b == test;
                  }), out.end());
    }
    out.insert(out.end(), license_rows.begin(), license_rows.end());
    out.insert(out.end(), ranks.begin(), ranks.end());
    if (!champ.empty()) out.push_back(champ);
    else if (!clear_champ) {
        for (const std::string& line : lines)
            if (key_of(line) == "champ") {
                out.push_back(line);
                break;
            }
    }
    out.push_back("end");
    std::string merged;
    for (const std::string& line : out) merged += line + "\n";
    return game::save_to_text(game::load_from_text(merged));
}

bool fill_career_capture(xs::LaunchMetadata& launch, const menu::flow::GameRequest& request, std::string* error) {
    game::GtModeSession* session = game::gt_mode_session();
    if (!session) {
        if (error) *error = "no active GT Mode session";
        return false;
    }
    std::string err;
    const std::string path = session->save_path();
    std::optional<game::GameState> base = game::read_save(path, &err);
    if (!base) {
        // A new game starts from hardware randomness, so its capture cannot be reconstructed deterministically.
        if (error) *error = host_path_exists(path) ? "the GT Mode save cannot be read" : "no deterministic base save exists";
        return false;
    }
    const std::string base_text = game::save_to_text(*base);
    const std::string live_text = game::save_to_text(session->gt().state());
    launch.base_save_existed = 1;
    launch.career_delta_lines = capture_career_delta(base_text, live_text, session->gt().state().ride,
                                                     ranking_keys_for(request), license_slots_for(request));
    launch.base_save_state_sha256 = career_sha256(launch, base_text);
    launch.capture_live_state_sha256 = career_sha256(launch, live_text);
    const std::string reconstructed = apply_career_delta(base_text, launch.career_delta_lines);
    if (reconstructed != live_text) {
        if (error) {
            const std::string keys = differing_record_keys(reconstructed, live_text);
            *error = "unscoped unsaved GT Mode progress";
            if (!keys.empty()) *error += " (" + keys + ")";
        }
        return false;
    }
    return true;
}

bool restore_career(const xs::LaunchMetadata& launch,
                    const std::function<std::optional<Bytes>(const std::string&)>& read, std::string* error) {
    if (!launch.base_save_existed) {
        if (error) *error = "checkpoint has no deterministic base save";
        return false;
    }
    const std::string path = game::current_save_path();
    std::string err;
    std::optional<game::GameState> base = game::read_save(path, &err);
    if (!base) {
        if (error) *error = "career save is missing or unreadable";
        return false;
    }
    const std::string base_text = game::save_to_text(*base);
    if (!career_matches(launch, base_text)) {
        if (error) *error = "career has changed";
        return false;
    }
    const std::string reconstructed_text = apply_career_delta(base_text, launch.career_delta_lines);
    if (!hash_equal(career_sha256(launch, reconstructed_text), launch.capture_live_state_sha256)) {
        if (error) *error = "career reconstruction proof failed";
        return false;
    }
    game::GameState reconstructed = game::load_from_text(reconstructed_text);
    game::GtModeSession* session = game::gt_mode_session();
    if (session) {
        if (!career_matches(launch, game::save_to_text(session->gt().state()))) {
            if (error) *error = "unsaved career progress differs";
            return false;
        }
        session->gt().state() = std::move(reconstructed);
        return true;
    }
    if (!game::ensure_gt_mode_session(read) || !(session = game::gt_mode_session())) {
        if (error) *error = "GT Mode session cannot be created";
        return false;
    }
    if (!career_matches(launch, game::save_to_text(session->gt().state()))) {
        if (error) *error = "career session does not match its save";
        return false;
    }
    session->gt().state() = std::move(reconstructed);
    return true;
}

} // namespace gt3r::race::suspend
