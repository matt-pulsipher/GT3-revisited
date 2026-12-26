#pragma once

// The lineup of a race the player sets up: one to kMaxCars CPU cars (as many as the course's field holds, set_limit), each any car in any of its colours with a skill, and the
// player's own place among them, pole first. Rows for the page that shows them (Quick race's custom race): the number of
// opponents, the player's place, every opponent's skill, then the lineup. The page keeps the cursor and the car page; action()
// says whose car is to be chosen. The page gives the grid the cars, and the limit its course's start grid sets (0: no room, no rows).
//
// A skill is one of the arcade's difficulties (skill_name): what it does to a car's driver is up to the race (the arcade race
// of that difficulty's driver overrides, GameRequest::opponent_skills).
//
// The online lobby's CPU cars page uses it too (set_min(0), set_texts: the players' place as a block of the grid, no car of its
// own), read-only for everyone but the host (set_read_only).

#include "app/lobby_pickers.h"
#include "base/config.h"

#include <algorithm>
#include <array>
#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gt3r {
namespace data {
class CarDatabase;
}

// Quick race's tire choices. A choice is a tire stage (the tyre records' +0x10, game::kTireTypes: 0 stock, 1 sports, 2 .. 8 the
// racing compounds from super-slick to super-soft, 9 simulation, 10 and 11 the arcade's racing and drift sets) or -1, the car's
// own tires (Default: the event's or the car's setup). The pages show it in two boxes: the kind (Default, Stock, Sports, Racing,
// Simulation, Arcade) and, for Racing and Arcade, the set. A dirt course fits every car's dirt tires (stage 12), whatever was
// chosen: the boxes show them, fixed.
namespace tire_choice {
enum Kind { kDefault, kStock, kSports, kRacing, kSimulation, kArcade, kDirt };
int kind(int stage);
const char* kind_name(int kind);
bool has_sets(int kind);
const char* set_name(int stage); // "Super-slick" .. "Super-soft", "Racing", "Drift"; "" for a kind of one set
std::string text(int stage);     // the two boxes in one: "Default", "Racing Soft", "Arcade Drift", ...
// What a car with tire stages `stages` (sim::exact::tire_stages) can be given: its sets but dirt (the race fits those on a dirt
// course itself); none on a dirt course.
std::vector<int> choices(const std::vector<int>& stages, bool dirt);
int valid(int stage, const std::vector<int>& choices); // `stage` when it is one of `choices`, else -1
// The next kind (`dir` -1 / +1) the choices have, on its first set; the next set of the choice's kind.
std::vector<int> kinds(const std::vector<int>& choices);
std::vector<int> sets(int stage, const std::vector<int>& choices);
MenuField::Place draw(Ui& ui, UiRect box, int index, bool focused, bool pressed, std::string_view label,
                      std::optional<int> stage, bool enabled, bool dirt);
int step_kind(int stage, int dir, const std::vector<int>& choices);
int step_set(int stage, int dir, const std::vector<int>& choices);
} // namespace tire_choice

class OpponentGrid {
public:
    static constexpr int kMaxCars = 31; // (a field of our own has up to 32 cars, the player's included)
    static constexpr int kDefaultCount = 5;             // the opponents of a lineup not set up yet (GT3's six-car races)
    static constexpr int kPlayer = kMaxCars; // who: the player, as against opponents 0 .. kMaxCars - 1
    static constexpr int kNobody = -1;
    static constexpr int kSkills = 4;
    static constexpr int kConceptSkills = 3; // a Gran Turismo Concept disc's single-race levels
    static constexpr int kDefaultSkill = 1;
    static constexpr float kRowH = 22, kCarH = 37;
    // "Easy" .. "Professional"; on a Gran Turismo Concept disc its levels "Normal", "Professional", "Ace".
    static const char* skill_name(int skill, bool concept_levels = false);
    static std::string ordinal(int n);        // "1st", "2nd", ...
    // The arcade race a skill's driver overrides come from on a course's surface (A{E,N,H,P}ST0001, dirt A?AD0001), and the
    // overrides themselves as this disc has them (nullopt: no such race on this disc).
    static std::string skill_race(int skill, bool dirt);
    static std::optional<std::array<u8, 16>> skill_driver(const data::CarDatabase& db, int skill, bool dirt);

    struct Car {
        std::string label; // the car it races as: a car, or an event's entry with its own parts
        int car = -1;      // its car on the car page (index into the list), -1 = an empty place
        int paint = 0, skill = kDefaultSkill;
        int tires = -1; // its tire choice (tire_choice), with set_tires on
    };

    // `cars` (the car page's list) and `side` (the cars' pictures and colours) must outlive the grid. `find`: a car's index in
    // `cars` from its label or an entry's, -1 = none.
    void attach(const std::vector<PickerCar>& cars, PickerSide& side, std::function<int(const std::string&)> find);
    // Another game's skills, easiest first (2 .. 4; the default: skill_name's), and its default.
    void set_skill_names(std::vector<std::string> names, int default_skill);

    // In config.ini, among a section's keys: opponents = <n>, opponent<k> = <car>:<paint>:<skill>[:<tire stage>], place =
    // <player's, 0 pole>, tires = <the player's tire stage> (a tire stage only when one was chosen).
    void read(const IniDocument& cfg, const std::string& section);
    void write(IniDocument& cfg, const std::string& section) const;
    // The labels a section's lineup holds, as list pages show it, and the player's place (no attach needed).
    static std::vector<std::string> labels(const IniDocument& cfg, const std::string& section);
    static int place_in(const IniDocument& cfg, const std::string& section);
    // "<car>:<paint>:<skill>[:<tire stage>]".
    static Car parse(const std::string& text);

    // The places not chosen yet: `entries` in turn (none: the car at `fallback`), each with a colour of its own; `count`
    // opponents when no number was chosen yet.
    void fill(const std::vector<std::string>& entries, int fallback, int count);
    void set_limit(int limit) { limit_ = std::clamp(limit, 0, kMaxCars); } // 0: no room, no rows
    int limit() const { return limit_; }
    void set_min(int n) { min_ = std::clamp(n, 0, 1); } // the fewest opponents (Quick race 1; the online lobby none)
    // The rows' words: the count's ("Opponents"), the place's ("Your place"); `players`: the lineup's row for the players'
    // place shows these words instead of the player's car (the online lobby: every player starts there).
    void set_texts(std::string count, std::string place, std::string players) {
        count_text_ = std::move(count), place_text_ = std::move(place), players_text_ = std::move(players);
    }
    void set_read_only(bool on) { read_only_ = on; } // no arrows; action() changes nothing
    // A Gran Turismo Concept disc: the skills are its three single-race levels (concept_cpu_driver).
    void set_concept_levels(bool on);
    bool concept_levels() const { return concept_; }
    int skills() const { return int(names_.size()); }
    const std::string& skill_text(int skill) const { return names_[size_t(std::clamp(skill, 0, skills() - 1))]; }
    int count() const { return count_; }
    void set_count(int n) { count_ = n; }
    void set_place(int k, Car c); // (finds its car)
    void set_car(int k, int car, int paint); // from the car page
    void set_player(int car, int paint) { player_car_ = car, player_paint_ = paint; } // the car its row shows
    void set_player_place(int place) { place_ = std::clamp(place, 0, kMaxCars); }
    // Per-car tires (Quick race's custom race; the online lobby has none): a Tires row under every car of the lineup, each
    // car's choices from `stages` (its tire stages by its label: sim::exact::tire_stages); `dirt`: the course fits every
    // car's dirt tires, the rows show them fixed.
    void set_tires(std::function<std::vector<int>(const std::string& label)> stages) { tire_stages_ = std::move(stages); }
    void set_dirt(bool on) { dirt_ = on; }
    bool tires() const { return bool(tire_stages_); }
    // A car's choices on this course (by its label), and its choice as the race takes it (-1 when not among them).
    std::vector<int> tire_choices(const std::string& label) const;
    int race_tires(int who) const; // who: an opponent or kPlayer
    void set_player_tires(int stage) { player_tires_ = stage; }
    int player_tires() const { return player_tires_; }
    // All tires cycles the sets available to at least one car. Cars without the selected set use Default.
    // A different choice on a car that could take the set makes the row read Mixed (nullopt).
    std::vector<int> all_tire_choices() const;
    std::vector<int> car_tire_choices(int who) const { return tire_choices(label_of(who)); }
    void set_car_tires(int who, int stage);
    void set_all_tires(int stage);
    void step_all_tires(int h);
    std::optional<int> all_tires() const;
    // The order the lineup shows the opponents in, pole first (opponent indices, one per shown opponent: the race's grid when
    // it orders them itself); empty or not one per shown opponent: as chosen. The player's place is kept.
    void set_order(std::vector<int> order) { order_ = std::move(order); }

    int shown() const; // the opponents racing: those chosen, as many as the limit allows (0 with no room, or none chosen)
    int player_place() const { return std::min(place_, shown()); } // 0 pole; `shown()` last
    const Car& car(int k) const { return cars_[size_t(k)]; }
    int paint_count(int car) const;

    // The rows: the number of opponents, the player's place, every opponent's skill, the lineup. (The place is a row of its own:
    // on the player's lineup row its arrows would move away under the finger.)
    static constexpr int kCountRow = 0, kPlaceRow = 1, kSkillRow = 2, kLineup = 3;
    int rows() const { return limit_ <= 0 ? 0 : shown() == 0 ? 1 : (shown() + 1) * (tire_stages_ ? 2 : 1) + kLineup; }
    int who(int row) const;     // an opponent's, kPlayer, or kNobody for the rows above the lineup
    int who_at(int place) const { return who(kLineup + place * (tire_stages_ ? 2 : 1)); } // the car on a place, 0 pole
    bool tire_row(int row) const { return tire_stages_ && row >= kLineup && (row - kLineup) % 2 == 1; } // (who(): its car's)
    float row_h(int row) const { return row < kLineup || tire_row(row) ? kRowH : kCarH; }
    // Cross (`cross`) or left / right (`h`) on a row: whose car to choose (who()), else kNobody (the grid changed itself). On a
    // Tires row a step of one changes the kind, a bigger one (L1 / R1) the set.
    int action(int row, int h, bool cross);
    MenuField::Place draw_field(Ui& ui, int row, UiRect box, int index, bool focused, bool pressed) const;
    // Direct selection uses the same ordering and limits as the shoulder buttons.
    std::vector<std::string> options(int row, int& current, std::string& title) const;
    void choose(int row, int choice);
    // The ids a row's parts go to the page's `hits` with, the row's as `row` and its arrows as `left` and `right`, each with `arg`;
    // a Tires row's second box's arrows as `left2` and `right2`.
    struct Hits {
        HitList& hits;
        const PointerInput& pointer;
        int row, left, right, arg;
        int left2 = -1, right2 = -1;
    };
    struct RowTheme {
        Color background, selection, edge;
        ValueArrowStyle left, right;
    };
    void render_row(Ui& ui, int row, const UiRect& r, bool focused, const Hits& h,
                    const RowTheme* theme = nullptr);

private:
    std::array<Car, kMaxCars> cars_;
    std::vector<int> order_;
    int count_ = 0, limit_ = kMaxCars, place_ = kMaxCars, min_ = 1;
    std::function<std::vector<int>(const std::string&)> tire_stages_;
    bool dirt_ = false;
    int player_tires_ = -1;
    int& tires_of(int who) { return who == kPlayer ? player_tires_ : cars_[size_t(who)].tires; }
    const std::string& label_of(int who) const;
    void render_tires(Ui& ui, int who, const UiRect& r, bool focused, const Hits& h);
    bool read_only_ = false;
    bool concept_ = false;
    std::vector<std::string> names_{"Easy", "Normal", "Hard", "Professional"};
    std::string count_text_ = "Opponents", place_text_ = "Your place", players_text_;
    int player_car_ = 0, player_paint_ = 0;
    const std::vector<PickerCar>* list_ = nullptr;
    PickerSide* side_ = nullptr;
    std::function<int(const std::string&)> find_;
};

} // namespace gt3r
