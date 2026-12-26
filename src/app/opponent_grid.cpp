#include "app/opponent_grid.h"

#include <cstdlib>

namespace gt3r {

namespace tire_choice {

int kind(int stage) {
    if (stage < 0) return kDefault;
    if (stage == 0) return kStock;
    if (stage == 1) return kSports;
    if (stage <= 8) return kRacing;
    if (stage == 9) return kSimulation;
    if (stage <= 11) return kArcade;
    return kDirt;
}

const char* kind_name(int k) {
    static const char* const kNames[] = {"Default", "Stock", "Sports", "Racing", "Simulation", "Arcade", "Dirt"};
    return kNames[std::clamp(k, 0, int(kDirt))];
}

bool has_sets(int k) { return k == kRacing || k == kArcade; }

const char* set_name(int stage) {
    static const char* const kRacingSets[] = {"Super-slick", "Slick", "Medium-slick", "Medium", "Medium-soft", "Soft", "Super-soft"};
    if (kind(stage) == kRacing) return kRacingSets[stage - 2];
    if (stage == 10) return "Racing";
    if (stage == 11) return "Drift";
    return "";
}

std::string text(int stage) {
    const std::string set = set_name(stage);
    return set.empty() ? kind_name(kind(stage)) : std::string(kind_name(kind(stage))) + " " + set;
}

std::vector<int> choices(const std::vector<int>& stages, bool dirt) {
    std::vector<int> out;
    if (dirt) return out;
    for (int s : stages)
        if (s >= 0 && s < 12) out.push_back(s);
    return out;
}

int valid(int stage, const std::vector<int>& choices) {
    return std::find(choices.begin(), choices.end(), stage) != choices.end() ? stage : -1;
}

std::vector<int> kinds(const std::vector<int>& choices) {
    std::vector<int> firsts = {-1}; // each kind's first set, Default first
    for (int s : choices)
        if (kind(s) != kind(firsts.back())) firsts.push_back(s);
    return firsts;
}

int step_kind(int stage, int dir, const std::vector<int>& choices) {
    const auto firsts = kinds(choices);
    int at = 0;
    for (size_t i = 0; i < firsts.size(); ++i)
        if (kind(firsts[i]) == kind(valid(stage, choices))) at = int(i);
    const int n = int(firsts.size());
    return firsts[size_t((at + (dir < 0 ? -1 : 1) + n) % n)];
}

std::vector<int> sets(int stage, const std::vector<int>& choices) {
    std::vector<int> out;
    for (int s : choices)
        if (kind(s) == kind(stage)) out.push_back(s);
    return out;
}

int step_set(int stage, int dir, const std::vector<int>& choices) {
    stage = valid(stage, choices);
    const auto list = sets(stage, choices);
    if (!has_sets(kind(stage)) || list.size() < 2) return stage;
    const int n = int(list.size()), at = int(std::find(list.begin(), list.end(), stage) - list.begin());
    return list[size_t((at + (dir < 0 ? -1 : 1) + n) % n)];
}

// The two selectors share one navigation row. A tap on the second opens its set list.
MenuField::Place draw(Ui& ui, UiRect box, int index, bool focused, bool pressed, std::string_view label,
                      std::optional<int> stage, bool enabled, bool dirt) {
    const int k = kind(stage.value_or(-1));
    MenuField field{MenuField::Style::Choice, label, dirt ? "Dirt" : stage ? kind_name(k) : "Mixed"};
    field.enabled = enabled;
    if (!enabled || !has_sets(k)) return field.draw(ui, box, focused, pressed, index);
    const float w = std::min(150.0f, box.w * 0.48f);
    const UiRect second{box.right() - w, box.y, w, box.h};
    auto place = field.draw(ui, {box.x, box.y, box.w - w, box.h}, focused, pressed, index);
    MenuField{MenuField::Style::Choice, {}, set_name(*stage)}.draw(ui, second, focused, pressed, index);
    place.r = box;
    place.more = second;
    return place;
}

} // namespace tire_choice

const char* OpponentGrid::skill_name(int skill, bool concept_levels) {
    static const char* const kNames[kSkills] = {"Easy", "Normal", "Hard", "Professional"};
    static const char* const kConcept[kConceptSkills] = {"Normal", "Professional", "Ace"};
    if (concept_levels) return kConcept[std::clamp(skill, 0, kConceptSkills - 1)];
    return kNames[std::clamp(skill, 0, kSkills - 1)];
}

void OpponentGrid::set_concept_levels(bool on) {
    concept_ = on;
    names_.clear();
    for (int k = 0; k < (on ? kConceptSkills : kSkills); ++k) names_.push_back(skill_name(k, on));
    for (Car& c : cars_) c.skill = std::clamp(c.skill, 0, skills() - 1);
}

std::string OpponentGrid::ordinal(int n) {
    const char* suf = (n % 100 >= 11 && n % 100 <= 13) ? "th" : n % 10 == 1 ? "st" : n % 10 == 2 ? "nd" : n % 10 == 3 ? "rd" : "th";
    return std::to_string(n) + suf;
}

void OpponentGrid::attach(const std::vector<PickerCar>& cars, PickerSide& side, std::function<int(const std::string&)> find) {
    list_ = &cars, side_ = &side, find_ = std::move(find);
}

void OpponentGrid::set_skill_names(std::vector<std::string> names, int default_skill) {
    names_ = std::move(names);
    for (Car& c : cars_) c.skill = std::clamp(default_skill, 0, skills() - 1);
}

OpponentGrid::Car OpponentGrid::parse(const std::string& text) {
    Car c;
    const size_t a = text.find(':'), b = a == std::string::npos ? a : text.find(':', a + 1);
    c.label = text.substr(0, a);
    if (a != std::string::npos) c.paint = std::max(0, std::atoi(text.c_str() + a + 1));
    if (b != std::string::npos) c.skill = std::clamp(std::atoi(text.c_str() + b + 1), 0, kSkills - 1);
    if (const size_t t = b == std::string::npos ? b : text.find(':', b + 1); t != std::string::npos)
        c.tires = std::clamp(std::atoi(text.c_str() + t + 1), -1, 11);
    return c;
}

void OpponentGrid::read(const IniDocument& cfg, const std::string& section) {
    count_ = std::clamp(std::atoi(cfg.get(section, "opponents").value_or("0").c_str()), 0, kMaxCars);
    place_ = place_in(cfg, section);
    player_tires_ = std::clamp(std::atoi(cfg.get(section, "tires").value_or("-1").c_str()), -1, 11);
    for (int k = 0; k < kMaxCars; ++k)
        set_place(k, parse(cfg.get(section, "opponent" + std::to_string(k + 1)).value_or("")));
}

void OpponentGrid::write(IniDocument& cfg, const std::string& section) const {
    cfg.set(section, "opponents", std::to_string(count_));
    cfg.set(section, "place", std::to_string(place_));
    if (player_tires_ >= 0) cfg.set(section, "tires", std::to_string(player_tires_));
    else if (cfg.get(section, "tires")) cfg.set(section, "tires", "-1");
    for (int k = 0; k < kMaxCars; ++k)
        if (const Car& c = cars_[size_t(k)]; c.car >= 0)
            cfg.set(section, "opponent" + std::to_string(k + 1),
                    c.label + ":" + std::to_string(c.paint) + ":" + std::to_string(c.skill) +
                        (c.tires >= 0 ? ":" + std::to_string(c.tires) : std::string()));
}

std::vector<std::string> OpponentGrid::labels(const IniDocument& cfg, const std::string& section) {
    std::vector<std::string> out;
    const int n = std::clamp(std::atoi(cfg.get(section, "opponents").value_or("0").c_str()), 0, kMaxCars);
    for (int k = 0; k < n; ++k) out.push_back(parse(cfg.get(section, "opponent" + std::to_string(k + 1)).value_or("")).label);
    return out;
}

int OpponentGrid::place_in(const IniDocument& cfg, const std::string& section) {
    return std::clamp(std::atoi(cfg.get(section, "place").value_or(std::to_string(kMaxCars)).c_str()), 0, kMaxCars);
}

void OpponentGrid::fill(const std::vector<std::string>& entries, int fallback, int count) {
    if (count_ <= 0) count_ = std::clamp(count, min_, kMaxCars);
    for (int k = 0; k < kMaxCars; ++k) {
        if (cars_[size_t(k)].car >= 0) continue;
        Car c;
        if (!entries.empty()) c.label = entries[size_t(k) % entries.size()];
        set_place(k, c);
        if (cars_[size_t(k)].car < 0) { // (an entry not among the cars)
            c.label = car_key((*list_)[size_t(fallback)]);
            set_place(k, c);
        }
        cars_[size_t(k)].paint = k % paint_count(cars_[size_t(k)].car);
    }
}

void OpponentGrid::set_place(int k, Car c) {
    c.car = c.label.empty() ? -1 : find_(c.label);
    c.skill = std::clamp(c.skill, 0, skills() - 1);
    cars_[size_t(k)] = std::move(c);
}

void OpponentGrid::set_car(int k, int car, int paint) {
    Car& c = cars_[size_t(k)];
    c.car = car;
    c.label = car_key((*list_)[size_t(car)]);
    c.paint = paint;
}

int OpponentGrid::shown() const { return limit_ > 0 ? std::clamp(count_, min_, limit_) : 0; }

int OpponentGrid::paint_count(int car) const {
    if (car < 0 || size_t(car) >= list_->size()) return 1;
    return std::max(1, int(side_->paints((*list_)[size_t(car)]).size()));
}

const std::string& OpponentGrid::label_of(int who) const {
    static const std::string kNone;
    if (who != kPlayer) return cars_[size_t(who)].label;
    return list_ && player_car_ >= 0 && size_t(player_car_) < list_->size() ? car_key((*list_)[size_t(player_car_)]) : kNone;
}

std::vector<int> OpponentGrid::tire_choices(const std::string& label) const {
    if (!tire_stages_ || label.empty()) return {};
    return tire_choice::choices(tire_stages_(label), dirt_);
}

int OpponentGrid::race_tires(int who) const {
    if (!tire_stages_ || who == kNobody) return -1;
    return tire_choice::valid(who == kPlayer ? player_tires_ : cars_[size_t(who)].tires, tire_choices(label_of(who)));
}

void OpponentGrid::set_car_tires(int who, int stage) {
    if (!read_only_ && tire_stages_ && !dirt_ && who >= 0 && (who < shown() || who == kPlayer))
        tires_of(who) = tire_choice::valid(stage, car_tire_choices(who));
}

void OpponentGrid::set_all_tires(int stage) {
    player_tires_ = tire_choice::valid(stage, tire_choices(label_of(kPlayer)));
    for (int k = 0; k < shown(); ++k) cars_[size_t(k)].tires = tire_choice::valid(stage, tire_choices(cars_[size_t(k)].label));
}

std::vector<int> OpponentGrid::all_tire_choices() const {
    std::vector<int> choices = tire_choices(label_of(kPlayer));
    for (int k = 0; k < shown(); ++k) {
        const auto car = tire_choices(label_of(k));
        choices.insert(choices.end(), car.begin(), car.end());
    }
    std::sort(choices.begin(), choices.end());
    choices.erase(std::unique(choices.begin(), choices.end()), choices.end());
    return choices;
}

void OpponentGrid::step_all_tires(int h) {
    if (!h || dirt_ || !tire_stages_) return;
    const auto choices = all_tire_choices();
    const int t = all_tires().value_or(-1);
    if (std::abs(h) > 1 && !tire_choice::has_sets(tire_choice::kind(t))) return;
    set_all_tires(std::abs(h) > 1 ? tire_choice::step_set(t, h, choices) : tire_choice::step_kind(t, h, choices));
}

std::optional<int> OpponentGrid::all_tires() const {
    // A fallback to Default must not reset the selector to Mixed on every step.
    int stage = race_tires(kPlayer);
    for (int k = 0; stage < 0 && k < shown(); ++k) stage = race_tires(k);
    if (stage < 0) return -1;
    const auto matches = [&](int who) {
        return race_tires(who) == tire_choice::valid(stage, tire_choices(label_of(who)));
    };
    if (!matches(kPlayer)) return std::nullopt;
    for (int k = 0; k < shown(); ++k)
        if (!matches(k)) return std::nullopt;
    return stage;
}

int OpponentGrid::who(int row) const {
    if (row < kLineup) return kNobody;
    const int at = (row - kLineup) / (tire_stages_ ? 2 : 1), place = player_place();
    if (at == place) return kPlayer;
    const int k = at < place ? at : at - 1;
    return int(order_.size()) == shown() && k < int(order_.size()) ? order_[size_t(k)] : k;
}

int OpponentGrid::action(int row, int h, bool cross) {
    if (limit_ <= 0 || read_only_) return kNobody;
    const int n = shown(), step = h < 0 ? -1 : 1;
    if (row == kCountRow) {
        const int span = limit_ - min_ + 1;
        if (h) count_ = (n - min_ + step + span) % span + min_;
        return kNobody;
    }
    if (row == kPlaceRow) {
        if (h) place_ = (player_place() + step + n + 1) % (n + 1);
        return kNobody;
    }
    if (row == kSkillRow) {
        const int skill = (cars_[0].skill + step + skills()) % skills();
        for (Car& c : cars_) c.skill = skill;
        return kNobody;
    }
    const int k = who(row);
    if (tire_row(row)) {
        if (!h || dirt_) return kNobody;
        int& t = tires_of(k);
        const std::vector<int> ch = tire_choices(label_of(k));
        t = std::abs(h) > 1 ? tire_choice::step_set(t, step, ch) : tire_choice::step_kind(t, step, ch);
        return kNobody;
    }
    if (cross) return k;
    if (k != kPlayer) cars_[size_t(k)].skill = (cars_[size_t(k)].skill + step + skills()) % skills();
    return kNobody;
}

MenuField::Place OpponentGrid::draw_field(Ui& ui, int row, UiRect r, int index, bool focused, bool pressed) const {
    const int n = shown();
    const int k = who(row);
    const bool player = k == kPlayer;
    if (tire_row(row)) {
        const auto stages = tire_stages_(label_of(k));
        const bool dirt = dirt_ && std::find(stages.begin(), stages.end(), 12) != stages.end();
        return tire_choice::draw(ui, r, index, focused, pressed, "Tires", race_tires(k),
                                 !read_only_ && !car_tire_choices(k).empty(), dirt);
    }
    std::string label, value;
    if (row == kCountRow) label = count_text_, value = n == 0 ? "None" : std::to_string(n);
    else if (row == kPlaceRow) {
        label = place_text_;
        value = ordinal(player_place() + 1) + " of " + std::to_string(n + 1);
        if (!players_text_.empty()) value = player_place() == 0 ? "On pole" : "Behind " + std::to_string(player_place());
    } else if (row == kSkillRow) {
        label = "Skill for all";
        const int skill = cars_[0].skill;
        value = std::all_of(cars_.begin(), cars_.begin() + n, [&](const Car& c) { return c.skill == skill; }) ? skill_text(skill) : "Mixed";
    } else {
        label = std::to_string((row - kLineup) / (tire_stages_ ? 2 : 1) + 1) + "   ";
        if (player && !players_text_.empty()) label += players_text_;
        else {
            const int car = player ? player_car_ : cars_[size_t(k)].car;
            if (player) label += "You   ";
            if (car >= 0 && size_t(car) < list_->size()) label += (*list_)[size_t(car)].name;
            else if (!player) label += cars_[size_t(k)].label;
        }
        if (!player) value = skill_text(cars_[size_t(k)].skill);
    }
    const bool editable = !read_only_ && !(player && !players_text_.empty());
    MenuField field{player ? MenuField::Style::Action : MenuField::Style::Choice, label, value};
    field.steps = !player;
    field.enabled = editable;
    return field.draw(ui, r, focused, pressed, index);
}

std::vector<std::string> OpponentGrid::options(int row, int& current, std::string& title) const {
    std::vector<std::string> names;
    if (read_only_ || row < 0 || row >= rows() || tire_row(row)) return names;
    if (row == kCountRow) {
        title = count_text_;
        current = shown() - min_;
        for (int i = min_; i <= limit_; ++i) names.push_back(i ? std::to_string(i) : "None");
    } else if (row == kPlaceRow) {
        title = place_text_;
        current = player_place();
        for (int i = 0; i <= shown(); ++i) names.push_back(ordinal(i + 1));
    } else if (int k = who(row); row == kSkillRow || (k >= 0 && k != kPlayer)) {
        title = row == kSkillRow ? "Skill for all" : "Driver skill";
        current = cars_[size_t(row == kSkillRow ? 0 : k)].skill;
        names = names_;
    }
    return names;
}

void OpponentGrid::choose(int row, int choice) {
    if (read_only_ || row < 0 || row >= rows() || tire_row(row) || choice < 0) return;
    if (row == kCountRow) count_ = std::clamp(min_ + choice, min_, limit_);
    else if (row == kPlaceRow) place_ = std::min(choice, shown());
    else if (choice < skills()) {
        if (row == kSkillRow) {
            for (auto& c : cars_) c.skill = choice;
        } else if (const int k = who(row); k >= 0 && k != kPlayer) {
            cars_[size_t(k)].skill = choice;
        }
    }
}

void OpponentGrid::render_tires(Ui& ui, int who, const UiRect& r, bool focused, const Hits& h) {
    const float y = r.y + 1, bh = r.h - 4, x = r.x + 84;
    const std::vector<int> ch = tire_choices(label_of(who));
    ui.text(x, r.y + (r.h - 2 - Ui::kChar) / 2, "Tires", focused ? colors::kAccent : colors::kDim);
    const float b1 = x + 44, w1 = 116, b2 = b1 + w1 + 6, w2 = r.right() - 4 - b2;
    if (dirt_ || ch.empty()) { // (the course's, or none to choose: the car's own)
        const std::vector<int> all = tire_stages_ ? tire_stages_(label_of(who)) : std::vector<int>{};
        const bool dirt = dirt_ && std::find(all.begin(), all.end(), 12) != all.end();
        ui.text(b1 + 30, r.y + (r.h - 2 - Ui::kChar) / 2, dirt ? "Dirt" : "Default", colors::kDim);
        return;
    }
    const int t = tire_choice::valid(tires_of(who), ch), kind = tire_choice::kind(t);
    if (read_only_) {
        ui.text(b1, r.y + (r.h - 2 - Ui::kChar) / 2, tire_choice::text(t), colors::kText);
        return;
    }
    value_arrows(ui, {b1, y, w1, bh}, tire_choice::kind_name(kind), colors::kText, h.hits, h.left, h.right, h.arg, h.pointer);
    if (tire_choice::has_sets(kind) && h.left2 >= 0)
        value_arrows(ui, {b2, y, w2, bh}, tire_choice::set_name(t), colors::kText, h.hits, h.left2, h.right2, h.arg, h.pointer);
}

void OpponentGrid::render_row(Ui& ui, int row, const UiRect& r, bool focused, const Hits& h,
                              const RowTheme* theme) {
    const int n = shown();
    if (theme) {
        ui.fill_round(r.x, r.y, r.w, r.h - 2, 4, focused ? theme->selection : theme->background);
        if (focused) ui.frame_round(r.x, r.y, r.w, r.h - 2, 4, 1, theme->edge);
    } else if (focused) {
        ui.fill_round(r.x, r.y, r.w, r.h - 2, 4, colors::kHighlight);
    }
    auto arrows = [&](const UiRect& rect, std::string_view value) {
        value_arrows(ui, rect, value, colors::kText, h.hits, h.left, h.right, h.arg, h.pointer,
                     0, theme ? &theme->left : nullptr, theme ? &theme->right : nullptr);
    };
    h.hits.add({r.x, r.y, r.w, r.h - 2}, h.row, h.arg);
    if (row < kLineup) {
        std::string label = count_text_, value = n == 0 ? "None" : std::to_string(n);
        if (row == kPlaceRow) {
            label = place_text_, value = ordinal(player_place() + 1) + " of " + std::to_string(n + 1);
            if (!players_text_.empty()) { // (a block of players: where it starts among the CPU cars)
                const int ahead = player_place();
                value = ahead == 0 ? "On pole" : "Behind " + std::to_string(ahead) + (ahead == 1 ? " car" : " cars");
            }
        }
        if (row == kSkillRow) {
            const int skill = cars_[0].skill;
            const bool same = std::all_of(cars_.begin(), cars_.begin() + n, [&](const Car& c) { return c.skill == skill; });
            label = "Skill for all", value = same ? skill_text(skill) : "Mixed";
        }
        ui.text(r.x + 6, r.y + (r.h - 2 - Ui::kChar) / 2, label, focused ? colors::kAccent : colors::kText);
        if (read_only_) ui.text_right(r.right() - 10, r.y + (r.h - 2 - Ui::kChar) / 2, value, colors::kText);
        else arrows({r.right() - 156, r.y + 1, 152, r.h - 4}, value);
        return;
    }
    const int k = who(row);
    const bool you = k == kPlayer;
    if (tire_row(row)) {
        render_tires(ui, k, r, focused, h);
        return;
    }
    if (you && !players_text_.empty()) { // (the players' place: no car of its own)
        if (!focused && !theme) ui.fill_round(r.x, r.y, r.w, r.h - 2, 4, colors::kPanel);
        ui.text(r.x + 6, r.y + 12, std::to_string((row - kLineup) / (tire_stages_ ? 2 : 1) + 1), focused ? colors::kAccent : colors::kDim);
        ui.text(r.x + 84, r.y + 12, Ui::clip(players_text_, r.right() - r.x - 90), colors::kAccent);
        return;
    }
    const int car = you ? player_car_ : cars_[size_t(k)].car, paint = you ? player_paint_ : cars_[size_t(k)].paint;
    auto skill_value = [&] {
        if (you) return;
        const std::string& v = skill_text(cars_[size_t(k)].skill);
        if (read_only_) ui.text_right(r.right() - 10, r.y + 12, v, colors::kText);
        else arrows({r.right() - 156, r.y + 4, 152, r.h - 10}, v);
    };
    if (car < 0 || size_t(car) >= list_->size()) { // (a car this machine's list lacks: its label)
        ui.text(r.x + 6, r.y + 12, std::to_string((row - kLineup) / (tire_stages_ ? 2 : 1) + 1), focused ? colors::kAccent : colors::kDim);
        ui.text(r.x + 84, r.y + 12, Ui::clip(you ? "You" : cars_[size_t(k)].label, r.right() - r.x - 250), colors::kDim);
        skill_value();
        return;
    }
    const PickerCar& c = (*list_)[size_t(car)];
    if (you && !focused && !theme) ui.fill_round(r.x, r.y, r.w, r.h - 2, 4, colors::kPanel);
    ui.text(r.x + 6, r.y + 12, std::to_string((row - kLineup) / (tire_stages_ ? 2 : 1) + 1), focused ? colors::kAccent : colors::kDim);
    side_->car_icon(c, SDL_FRect{r.x + 20, r.y + 2, 58, 31});
    const float tx = r.x + 84, room = (you ? r.right() - 6 : r.right() - 160) - tx;
    ui.text(tx, r.y + 4, Ui::clip(you ? "You: " + c.name : c.name, room), focused || you ? colors::kAccent : colors::kText);
    std::vector<PaintInfo> pal = side_->paints(c);
    if (pal.size() > 1) { // (a race car has its one livery)
        const PaintInfo& p = pal[size_t(std::clamp(paint, 0, int(pal.size()) - 1))];
        draw_paint_chip(ui, tx, r.y + 18, 18, 9, p.rgb, false);
        ui.text(tx + 23, r.y + 18, Ui::clip(p.name, room - 23), colors::kDim);
    }
    skill_value();
}

} // namespace gt3r
