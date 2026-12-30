// The shared car picker (app/lobby_pickers.h).

#include "app/lobby_pickers.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <map>

namespace gt3r {

namespace {

// The characters a page can draw: ASCII's and whole UTF-8 ones ("Citroën"), without control characters and stray bytes.
std::string printable(const std::string& s) {
    std::string out;
    for (size_t i = 0; i < s.size();) {
        const u8 c = u8(s[i]);
        size_t n = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
        for (size_t k = 1; k < n; ++k)
            if (i + k >= s.size() || (u8(s[i + k]) & 0xC0) != 0x80) n = 0;
        if (n > 1 || (n == 1 && c >= 0x20 && c != 0x7F)) out.append(s, i, n);
        i += std::max<size_t>(n, 1);
    }
    return out;
}

// "ASTON MARTIN" -> "Aston Martin".
std::string title_case(const std::string& s) {
    // Keep initialisms and names that already have the maker's casing.
    if (s.size() <= 3 || std::any_of(s.begin(), s.end(), [](unsigned char c) { return std::islower(c); })) return s;
    std::string out = s;
    bool start = true;
    for (char& c : out) {
        c = start ? char(std::toupper(u8(c))) : char(std::tolower(u8(c)));
        start = !std::isalnum(u8(c));
    }
    return out;
}

Color paint_color(const PaintInfo& p) {
    return Color{u8(p.rgb), u8(p.rgb >> 8), u8(p.rgb >> 16), 255};
}

std::string paint_name(const PaintInfo& p, int index) {
    return p.name.empty() ? "Paint " + std::to_string(index + 1) : p.name;
}

std::string_view model_name(const PickerCar& car, std::string_view maker = {}) {
    std::string_view name = car.name;
    if (name.starts_with("Garage: ")) name.remove_prefix(8);
    // Only trim a complete maker word already shown in the heading.
    // Keep the full name on the sheet and in mixed lists.
    if (!maker.empty() && name.size() > maker.size() + 1 && name[maker.size()] == ' ' &&
        SDL_strncasecmp(name.data(), maker.data(), maker.size()) == 0)
        name.remove_prefix(maker.size() + 1);
    return name;
}

} // namespace

// "ASTON MARTIN", "aston_martin" -> "astonmartin". Letters past ASCII are kept as they are (a Japanese disc's makers: without
// them every one of those names is the same empty key).
std::string maker_key(const std::string& s) {
    std::string out;
    for (char c : s)
        if (u8(c) >= 0x80) out.push_back(c);
        else if (std::isalnum(u8(c))) out.push_back(char(std::tolower(u8(c))));
    return out;
}

std::string PickerSide::maker_title(const std::string& maker) { return title_case(maker); }

// --- car picker ---

namespace {
using Order = PickerFilter::Order;

int number(const PickerStats& s, Order order) {
    switch (order) {
    case Order::Power: return s.power;
    case Order::Weight: return s.weight;
    case Order::Year: return s.year;
    case Order::Displacement: return s.cc;
    default: return 0;
    }
}

std::string sort_title(Order order, bool descending) {
    switch (order) {
    case Order::Power: return descending ? "Power (highest first)" : "Power (lowest first)";
    case Order::Weight: return descending ? "Weight (heaviest first)" : "Weight (lightest first)";
    case Order::Year: return descending ? "Year (newest first)" : "Year (oldest first)";
    case Order::Displacement: return descending ? "Displacement (largest first)" : "Displacement (smallest first)";
    default: return descending ? "Name (Z to A)" : "Name (A to Z)";
    }
}

std::string value_of(const PickerStats::Fields& fields, const std::string& key) {
    for (const auto& [name, value] : fields)
        if (name == key) return value;
    return {};
}

std::string row_stat(const PickerStats& s, Order order) {
    const int n = number(s, order);
    if (order == Order::Name) return s.cc ? std::to_string(s.cc) + " cc" : value_of(s.categories, "Drive");
    if (!n) return "--";
    return std::to_string(n) + (order == Order::Power ? " " + s.unit : order == Order::Weight ? " kg" :
                                order == Order::Displacement ? " cc" : "");
}
} // namespace

bool CarPages::listed(size_t i, const std::string& key, const PickerFilter* filter) const {
    if (filtering() && !allowed_(int(i))) return false;
    if (filter) {
        const auto& fields = stats_[i].categories;
        for (const auto& choice : filter->selected)
            if (std::find(fields.begin(), fields.end(), choice) == fields.end()) return false;
    }
    const auto& car = (*cars_)[i];
    return key.empty() || menu_key(car.maker + car.name + car.label).find(key) != std::string::npos;
}

std::string CarPages::summary() const {
    std::string info = query_;
    if (const auto* f = settings()) {
        auto add = [&](const std::string& text) {
            if (!info.empty()) info += " / ";
            info += text;
        };
        for (const auto& field : f->selected) add(field.second);
        if (f->order != Order::Name || f->descending) add(sort_title(f->order, f->descending));
    }
    return info;
}

void CarPages::open_options(int row) {
    editing_ = -1;
    int count = 0;
    const auto key = menu_key(query_);
    for (size_t i = 0; i < stats_.size(); ++i)
        if (listed(i, key, &draft_)) ++count;
    std::vector<std::string> choices;
    for (const auto& name : fields_) {
        auto value = value_of(draft_.selected, name);
        choices.push_back(name + "    " + (value.empty() ? "Any" : value));
    }
    choices.push_back("Sort    " + sort_title(draft_.order, draft_.descending));
    choices.push_back("Show results (" + std::to_string(count) + ")");
    choices.push_back("Reset filters and sort");
    options_.open("Filter and sort", std::move(choices), row);
}

void CarPages::choose_option(int row) {
    const int sort = int(fields_.size());
    if (editing_ >= 0) {
        if (row >= 0 && editing_ == sort) {
            draft_.order = orders_[size_t(row / 2)];
            draft_.descending = row % 2 != 0;
        } else if (row >= 0) {
            const auto& field = fields_[size_t(editing_)];
            std::erase_if(draft_.selected, [&](const auto& entry) { return entry.first == field; });
            if (row) draft_.selected.emplace_back(field, values_[size_t(row)]);
        }
        open_options(editing_);
    } else if (row == sort + 2) {
        draft_ = {};
        open_options(sort + 1);
    } else if (row == sort + 1) {
        *settings() = draft_;
        // Results span all makers. Preserve the model and its paint if it still matches.
        in_group_ = false;
        regroup();
        if (groups_.empty()) return;
        const auto& all = groups_.front().cars;
        const auto it = std::find(all.begin(), all.end(), car_);
        enter_group(0, it == all.end() ? 0 : int(it - all.begin()));
    } else if (row == sort) {
        editing_ = row;
        std::vector<std::string> choices;
        int selected = 0;
        for (const auto order : orders_) {
            if (order == draft_.order) selected = int(choices.size()) + int(draft_.descending);
            choices.push_back(sort_title(order, false));
            choices.push_back(sort_title(order, true));
        }
        options_.open("Sort by", std::move(choices), selected);
    } else if (row >= 0) {
        editing_ = row;
        const auto& field = fields_[size_t(row)];
        values_ = {"Any"};
        for (const auto& s : stats_) {
            auto value = value_of(s.categories, field);
            if (!value.empty()) values_.push_back(std::move(value));
        }
        std::sort(values_.begin() + 1, values_.end());
        values_.erase(std::unique(values_.begin(), values_.end()), values_.end());
        const auto it = std::find(values_.begin(), values_.end(), value_of(draft_.selected, field));
        options_.open(field, values_, it == values_.end() ? 0 : int(it - values_.begin()));
    }
}

// Maker page: the garage first, then the makers by dealer region in GT Mode's order (Japan,
// USA, Germany, ...) and name; makers without a dealer last. Class page: the arcade class
// page's order, classes C, B, A, S, rally cars, then the garage. Only the allowed cars when
// filtering; groups left empty are dropped.
void CarPages::build_groups() {
    groups_.clear();
    const std::string key = menu_key(query_);
    auto include = [&](size_t i) { return listed(i, key, settings()); };
    if (catalog_) {
        Group all{"", "All makers", {}};
        for (size_t i = 0; i < cars_->size(); ++i)
            if (include(i)) all.cars.push_back(int(i));
        if (all.cars.empty()) return;
        groups_.push_back(std::move(all));
        // A catalog search already spans makers. Show the matching
        // models directly, including when they come from several makers.
        if (!key.empty()) return;
    }
    Group garage{"", "Garage", {}, -1, by_class_ ? 0 : -1};
    for (size_t i = 0; i < cars_->size(); ++i)
        if ((*cars_)[i].garage >= 0 && include(i)) garage.cars.push_back(int(i));
    if (by_class_) {
        for (int k = 1; k <= side_->classes(); ++k) {
            Group g{"", side_->class_name(k), {}, -1, k};
            for (size_t i = 0; i < cars_->size(); ++i) {
                const PickerCar& c = (*cars_)[i];
                if (c.garage < 0 && c.arcade_class == k && include(i)) g.cars.push_back(int(i));
            }
            if (!g.cars.empty()) groups_.push_back(std::move(g));
        }
        if (!garage.cars.empty()) groups_.push_back(std::move(garage));
        return;
    }
    // By maker_key(): the database spells some makers two ways ("CHEVROLET" with and without
    // a trailing space).
    std::map<std::string, std::pair<std::string, std::vector<int>>> by_maker;
    for (size_t i = 0; i < cars_->size(); ++i) {
        const PickerCar& c = (*cars_)[i];
        if (c.garage >= 0 || !c.arcade.empty() || !include(i)) continue; // arcade cars: the class page
        std::string maker = printable(c.maker);
        while (!maker.empty() && maker.back() == ' ') maker.pop_back();
        if (maker.empty() || maker == "-") maker = "Other";
        auto& g = by_maker[maker_key(maker)];
        if (g.first.empty()) g.first = maker;
        g.second.push_back(int(i));
    }
    if (!garage.cars.empty()) groups_.push_back(std::move(garage));
    size_t first = groups_.size();
    for (auto& [key, g] : by_maker)
        groups_.push_back({g.first, side_->maker_title(g.first), std::move(g.second), side_->maker_region(g.first), -1});
    std::stable_sort(groups_.begin() + ptrdiff_t(first), groups_.end(), [](const Group& a, const Group& b) {
        return unsigned(a.region) < unsigned(b.region); // -1 (no dealer) last
    });
}

bool CarPages::regroup() {
    build_groups();
    if (const auto* f = settings(); f && (f->order != Order::Name || f->descending)) {
        for (auto& group : groups_) {
            std::stable_sort(group.cars.begin(), group.cars.end(), [&](int a, int b) {
                if (f->order == Order::Name) return (*cars_)[size_t(a)].name > (*cars_)[size_t(b)].name;
                const int x = number(stats_[size_t(a)], f->order), y = number(stats_[size_t(b)], f->order);
                if (!x || !y) return x > y; // unpublished figures last in either direction
                return f->descending ? x > y : x < y;
            });
        }
    }
    bool found = false;
    // Prefer the actual maker over the aggregate catalog entry.
    const size_t first = catalog_ && groups_.size() > 1 ? 1 : 0;
    for (size_t g = first; g < groups_.size() && !found; ++g)
        for (size_t k = 0; k < groups_[g].cars.size() && !found; ++k)
            if (groups_[g].cars[k] == car_) group_ = int(g), pos_ = int(k), found = true;
    if (!found) {
        in_group_ = false;
        group_ = std::clamp(group_, 0, std::max(0, int(groups_.size()) - 1));
        pos_ = 0;
    }
    index_.stop();
    reset_list();
    facts_.jump(0);
    paints_.close();
    hits_.clear();
    follow_ = true;
    held_ = -1;
    return found;
}

void CarPages::open(PickerSide& side, const std::vector<PickerCar>& cars, int selected, int paint,
                     std::function<std::string(int, int)> note, std::function<bool(int)> allowed, Entry entry) {
    side_ = &side;
    cars_ = &cars;
    note_ = std::move(note);
    allowed_ = std::move(allowed);
    current_ = car_ = selected >= 0 && selected < int(cars.size()) ? selected : -1;
    current_paint_ = paint_ = current_ >= 0 ? std::max(0, paint) : 0;
    random_paint_ = current_ >= 0 && paint < 0;
    group_ = 0;
    index_ = {};
    pointer_.clear();
    query_.clear();
    search_.close();
    options_.close();
    if (settings()) {
        stats_.clear();
        stats_.reserve(cars.size());
        fields_.clear();
        for (const auto& car : cars) {
            auto& s = stats_.emplace_back(side.stock(car));
            std::erase_if(s.details, [](const auto& pair) { return pair.second.empty(); });
            for (const auto& field : s.categories)
                if (std::find(fields_.begin(), fields_.end(), field.first) == fields_.end()) fields_.push_back(field.first);
        }
        for (const auto& field : settings()->selected)
            if (std::find(fields_.begin(), fields_.end(), field.first) == fields_.end()) fields_.push_back(field.first);
        orders_ = {Order::Name};
        for (auto order : {Order::Power, Order::Weight, Order::Year, Order::Displacement})
            if (std::any_of(stats_.begin(), stats_.end(), [=](const auto& s) { return number(s, order) > 0; }))
                orders_.push_back(order);
    }
    has_classes_ = std::any_of(cars.begin(), cars.end(), [](const PickerCar& c) { return c.arcade_class > 0; });
    if (!has_classes_) by_class_ = false;
    // A GT3 arcade variant may exist only under Classes. Prefer the
    // player's index when a rule hides the current car from both.
    in_group_ = entry == Entry::Model;
    if (!regroup() && has_classes_ && (current_ >= 0 || groups_.empty())) {
        const bool had_groups = !groups_.empty();
        by_class_ = !by_class_;
        in_group_ = entry == Entry::Model;
        if (!regroup() && had_groups) {
            by_class_ = !by_class_;
            regroup();
        }
    }
}

void CarPages::reset_list() {
    paint_rows_ = 0;
    if (in_group_ && colors() && groups_[size_t(group_)].cars.size() == 1) {
        const auto& car = (*cars_)[size_t(car_)];
        if (car.garage < 0) {
            const int count = int(side_->paints(car).size());
            if (count > 1) paint_rows_ = count;
        }
    }
    if (paint_rows_) paint_ = std::clamp(paint_, 0, paint_rows_ - 1);
    models_.reset(paint_rows_ ? paint_ : pos_);
}

void CarPages::enter_group(int g, int pos) {
    group_ = g;
    pos_ = pos;
    in_group_ = true;
    const int next = groups_[size_t(g)].cars[size_t(pos)];
    if (next != car_) paint_ = next == current_ ? current_paint_ : 0;
    car_ = next;
    reset_list();
    facts_.jump(0);
    index_.stop();
}

void CarPages::show_groups() {
    // Reveal the maker we just browsed, including after a search. The
    // pinned vehicle and its paint only change when the caller confirms.
    in_group_ = false;
    if (!query_.empty()) filter({});
    car_ = current_;
    paint_ = current_paint_;
    follow_ = true;
    held_ = -1;
}

void CarPages::set_pos(int pos) {
    const Group& g = groups_[size_t(group_)];
    int to = std::clamp(pos, 0, int(g.cars.size()) - 1);
    if (to == pos_) {
        side_->sound("disable"); // the strip clamps at its ends
        return;
    }
    pos_ = to;
    car_ = g.cars[size_t(pos_)];
    paint_ = car_ == current_ ? current_paint_ : 0;
    models_.focus(pos_);
    facts_.jump(0);
    side_->sound("cursor");
}

void CarPages::set_paint(int paint) {
    const PickerCar& c = (*cars_)[size_t(car_)];
    int count = c.garage >= 0 ? 1 : int(side_->paints(c).size());
    int to = std::clamp(paint, 0, std::max(0, count - 1));
    if (to != paint_) {
        paint_ = to;
        if (paint_rows_) models_.focus(to);
        side_->sound("cursor");
    }
    else side_->sound("disable");
}

CarPages::Result CarPages::footer_action(int which) {
    switch (which) {
    case kChoose:
        if (in_group_) {
            side_->sound("ok");
            return Result::Chosen;
        }
        if (!groups_.empty()) { // Focus the current vehicle when it belongs to this group.
            side_->sound("ok");
            int pos = 0;
            for (size_t k = 0; k < groups_[size_t(group_)].cars.size(); ++k)
                if (groups_[size_t(group_)].cars[k] == car_) pos = int(k);
            enter_group(group_, pos);
        }
        break;
    case kBack: {
        side_->sound("cancel");
        const bool at_index = !in_group_;
        show_groups();
        return at_index ? Result::Cancelled : Result::None;
    }
    case kOptions:
        draft_ = *settings();
        open_options();
        break;
    case kSearch: find(); break;
    case kClear: filter({}); break;
    case kPrev: case kNext:
        set_paint(paint_ + (which == kNext ? 1 : -1));
        break;
    case kPaint: {
        if (!colors() || paint_rows_) break;
        const auto& c = (*cars_)[size_t(car_)];
        if (c.garage >= 0) break;
        const auto palette = side_->paints(c);
        if (palette.size() < 2) break;
        std::vector<std::string> names;
        for (const auto& p : palette) names.push_back(paint_name(p, int(names.size())));
        paints_.open("Paint", std::move(names), paint_);
        break;
    }
    case kToggleFavorite: { // The car stays listed until the page is opened again.
        if (!in_group_) break;
        const PickerCar& c = (*cars_)[size_t(car_)];
        if (c.garage >= 0 || !side_->can_change_favorites()) break;
        side_->set_favorite(c, !side_->favorite(c));
        side_->sound("ok");
        break;
    }
    case kToggleFilter:
        if (!allowed_) break;
        allowed_only_ = !allowed_only_;
        side_->sound("ok");
        regroup();
        break;
    case kSwitchView:
        if (!has_classes_) break;
        by_class_ = !by_class_;
        side_->sound("cursor");
        in_group_ = false;
        group_ = 0; // the other page from its first tile (or at the car)
        regroup();
        break;
    default: break;
    }
    return Result::None;
}


void CarPages::find() {
    search_.open(SDL_GetRenderWindow(side_->renderer()), bikes() ? "Find a bike" : "Find a car", query_);
}

void CarPages::filter(std::string query) {
    query_ = std::move(query);
    regroup();
    if (!query_.empty() && groups_.size() == 1) {
        if (!in_group_) enter_group(0, pos_);
    } else if (!query_.empty()) {
        in_group_ = false;
    }
}

bool CarPages::clickable(float x, float y) const {
    if (options_.active()) return options_.clickable(x, y);
    if (search_.active()) return search_.clickable(x, y);
    if (paints_.active()) return paints_.clickable(x, y);
    return hits_.at(x, y) || (in_group_ ? models_.at(x, y) : index_.at(x, y)) >= 0;
}

CarPages::Result CarPages::pointer_actions(std::span<const MenuAction> actions) {
    const double dt = side_->menu().dt();
    if (in_group_) {
        const int count = paint_rows_ ? paint_rows_ : int(groups_[size_t(group_)].cars.size());
        const int hit = models_.update({}, actions, dt, count);
        if (hit >= 0) {
            if (hit == (paint_rows_ ? paint_ : pos_)) return footer_action(kChoose);
            if (paint_rows_) set_paint(hit);
            else set_pos(hit);
            return Result::None;
        }
        facts_.tick(dt);
    } else index_.tick(dt);
    for (const auto& a : actions) {
        using K = MenuAction::Kind;
        if (a.kind == K::Back) return footer_action(kBack);
        const int held = held_;
        held_ = -1;
        if (in_group_) {
            if (facts_.input(a)) continue;
        } else {
            if (index_.input(a)) continue;
            const int row = index_.at(a.x, a.y);
            if (row >= 0 && index_.view().w > 0) {
                const int col = int((a.x - index_.view().x) * float(cols_) / index_.view().w);
                const int i = row * cols_ + col;
                if (i < int(groups_.size())) {
                    if (a.kind == K::Press || a.kind == K::Hover) held_ = i;
                    if (a.kind == K::Click && (held < 0 || held == i)) {
                        group_ = i;
                        return footer_action(kChoose);
                    }
                }
            }
        }
        if (a.kind == K::Click)
            if (const auto* h = hits_.at(a.x, a.y)) return footer_action(h->id);
    }
    return Result::None;
}

CarPages::Result CarPages::update() {
    const MenuInput& m = side_->menu();
    const auto actions = pointer_.take();
    if (options_.active()) {
        const int row = options_.update(m, actions, m.dt());
        if (row != -2) choose_option(row);
        return Result::None;
    }
    if (search_.active()) {
        std::string query;
        if (search_.update(m, actions, query)) filter(std::move(query));
        return Result::None;
    }
    if (paints_.active()) {
        const int i = paints_.update(m, actions, m.dt());
        if (i >= 0 && i != paint_) set_paint(i);
        return Result::None;
    }
    if (search_.requested(m)) return footer_action(kSearch);
    if (m.pressed(PadButton::R2) && !query_.empty()) return footer_action(kClear);
    if (const auto result = pointer_actions(actions); result != Result::None) return result;
    if (std::any_of(actions.begin(), actions.end(), [](const auto& a) {
            return a.kind == MenuAction::Kind::Click || a.kind == MenuAction::Kind::Back;
        })) return Result::None;
    if (settings() && m.pressed(PadButton::Square)) return footer_action(kOptions);
    if (allowed_ && m.pressed(PadButton::Square)) return footer_action(kToggleFilter);
    if (!in_group_ && (m.pressed(PadButton::L1) || m.pressed(PadButton::R1))) return footer_action(kSwitchView);
    if (groups_.empty()) {
        if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return footer_action(kBack);
        return Result::None;
    }
    if (!in_group_) {
        if (int step = m.horizontal() + m.vertical() * cols_) {
            const int to = std::clamp(group_ + step, 0, int(groups_.size()) - 1);
            if (to != group_) group_ = to, follow_ = true, held_ = -1, side_->sound("cursor");
            else side_->sound("disable");
        }
        if (m.pressed(PadButton::Cross)) return footer_action(kChoose);
        if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return footer_action(kBack);
        return Result::None;
    }
    const int step = m.pressed(PadButton::L1) ? -10 : m.pressed(PadButton::R1) ? 10 : m.vertical();
    if (step && paint_rows_) set_paint(paint_ + step);
    else if (step) set_pos(pos_ + step);
    else if (const int h = m.horizontal(); h && colors()) set_paint(paint_ + h);
    if (m.pressed(PadButton::Select)) return footer_action(kToggleFavorite);
    if (m.pressed(PadButton::Start)) return footer_action(kPaint);
    if (m.pressed(PadButton::Cross)) return footer_action(kChoose);
    if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return footer_action(kBack);
    return Result::None;
}

void CarPages::render(Ui& ui) {
    hits_.clear();
    ui.clear();
    const UiRect safe = ui.safe();
    const std::string groups = by_class_ ? "Classes" : "Makers";
    const std::string title = in_group_ ? groups_[size_t(group_)].title : groups;
    std::string info = summary();
    if (ui.menu_device() == MenuDevice::Controller) {
        if (allowed_) {
            if (!info.empty()) info += "    /    ";
            info += filtering() ? (bikes() ? "Eligible bikes" : "Eligible cars") : (bikes() ? "All bikes" : "All cars");
        }
        const std::string parent = catalog_ && !allowed_ ? catalog_->title
                                   : bikes() ? "Change bike" : current_ < 0 ? "Choose a car" : "Change car";
        menu_path(ui, in_group_ ? groups : parent, title, info);
    } else {
        UiRect back;
        const float end = safe.right() - (settings() ? 106 : 0) - (allowed_ ? 85 : 0) - 72 - (in_group_ ? 91 : has_classes_ ? 82 : 0);
        const auto& hint = !in_group_ && info.empty() && catalog_ && !allowed_ ? catalog_->title : info;
        menu_header(ui, title, hint, &back, in_group_ ? groups : "Cancel", end);
        hits_.add(back, kBack);
        float edge = safe.right();
        auto button = [&](std::string_view text, float width, int key, bool selected = false) {
            const UiRect r{edge - width, safe.y, width, ui.header_height()};
            edge = r.x;
            hits_.add(r, key);
            menu_button(ui, r, text, selected || hovering(pointer_, r));
        };
        if (in_group_) button(bikes() ? "Use bike" : "Use car", 91, kChoose, ui.touch());
        if (allowed_) button(filtering() ? "Eligible" : bikes() ? "All bikes" : "All cars", 85, kToggleFilter, filtering());
        if (settings()) button("Filter / Sort", 106, kOptions, settings()->active());
        if (query_.empty()) button("Find", 72, kSearch);
        else button("Clear", 72, kClear);
        if (!in_group_ && has_classes_) button(by_class_ ? "Makers" : "Classes", 82, kSwitchView);
    }
    if (in_group_) render_cars(ui);
    else render_groups(ui);
    search_.draw(ui);
    options_.draw(ui);
}

void CarPages::render_current(Ui& ui, UiRect& body) {
    if (current_ < 0 || current_ >= int(cars_->size())) return;
    const auto& c = (*cars_)[size_t(current_)];
    const auto& p = ui.palette();
    const UiRect bar{body.x, body.y, body.w, ui.touch() ? 48.0f : 52.0f};
    ui.gradient(bar, p.panel, p.dark);
    ui.fill(bar.x, bar.y + 2, 3, bar.h - 4, p.select);
    const float w = std::min(116.0f, bar.w * .16f);
    const SDL_FRect dst{bar.x + 7, bar.y + 2, w - 10, bar.h - 4};
    if (!side_->draw_car(ui, dst, c, c.garage >= 0 ? c.paint : current_paint_)) side_->car_icon(c, dst);
    const auto palette = side_->paints(c);
    float end = bar.right() - 14;
    if (random_paint_) {
        const float text = Ui::measure("Random paint", 16) + 3;
        ui.label({end - text, bar.y, text, bar.h}, "Random paint", 16, p.ink, 1);
        end -= text + 12;
    } else if (!palette.empty()) {
        const int paint = c.garage >= 0 ? 0 : std::clamp(current_paint_, 0, int(palette.size()) - 1);
        const auto& chip = palette[size_t(paint)];
        const std::string name = paint_name(chip, paint);
        const float text = std::min(bar.w * .32f, Ui::measure(name, 16) + 3);
        ui.label({end - text, bar.y, text, bar.h}, name, 16, p.ink, 1);
        end -= text + 35;
        ui.fill(end, bar.y + bar.h / 2 - 7, 24, 14, paint_color(chip));
        ui.frame(end, bar.y + bar.h / 2 - 7, 24, 14, p.muted);
    }
    const float x = bar.x + w + 7;
    ui.label({x, bar.y + 1, end - x - 8, 20}, bikes() ? "Current bike" : "Current car", 14, p.muted);
    ui.label({x, bar.y + 19, end - x - 8, bar.h - 21}, model_name(c), 18, p.ink, 0, FontFace::Title);
    body.y += bar.h + 3;
    body.h -= bar.h + 3;
}

void CarPages::render_groups(Ui& ui) {
    UiRect body = menu_body(ui);
    render_current(ui, body);
    const int n = int(groups_.size());
    if (!n) {
        menu_note(ui, {body.x, body.y, body.w, ui.row_height()}, !query_.empty() ? "No matches for " + query_ :
                  settings() && settings()->active() ? "No matches. Change or reset the filters." :
                  filtering() ? (bikes() ? "No eligible bikes" : "No eligible cars") : bikes() ? "No bikes" : "No cars");
    } else {
        // Only a handful of classes. Keep the full maker index dense.
        const int cols = by_class_ ? 1 : std::clamp(int(body.w / 207), 2, 4);
        float pitch = ui.touch() ? picker_pitch(ui, body.h) : body.h / std::max(1.0f, std::floor(body.h / 35.0f));
        if (by_class_) {
            pitch = std::clamp(std::floor(body.h / float(n)), 48.0f, 70.0f);
            const float w = std::min(body.w, 562.0f), h = std::min(body.h, pitch * float(n));
            body = {body.x + (body.w - w) / 2, body.y + (body.h - h) / 2, w, h};
        }
        const float width = body.w / float(cols);
        const int rows = (n + cols - 1) / cols;
        const bool reveal = std::exchange(follow_, false) || cols != cols_ || body.h != index_.view().h;
        cols_ = cols;
        index_.layout(body, float(rows) * pitch, pitch);
        if (reveal) index_.show_row(group_ / cols);
        MenuClip clip(ui, body);
        ui.fill(body.x, body.y, body.w, body.h, ui.palette().dark);
        for (int i = index_.first() * cols; i < std::min(n, index_.end() * cols); ++i) {
            const auto& g = groups_[size_t(i)];
            const UiRect r{body.x + width * float(i % cols), index_.row(i / cols).y, width - 2, pitch};
            auto count = std::to_string(g.cars.size());
            if (by_class_) count += g.cars.size() == 1 ? " car" : " cars";
            menu_row(ui, r, g.title, count, i == group_, false, true, held_ == i);
            if (!by_class_) ui.fill(r.right(), r.y, 1, pitch, ui.palette().panel);
            else if (r.w > 310) side_->class_logo(g.cls, {r.x + (r.w - 132) / 2, r.y + 5, 132, r.h - 10});
        }
        index_.draw(ui);
    }
    std::string hint = n ? "{Arrows} Browse    {Cross} Open" : "";
    if (has_classes_) hint += by_class_ ? "    {L1}/{R1} Makers" : "    {L1}/{R1} Classes";
    if (allowed_) hint += filtering() ? (bikes() ? "    {Square} All bikes" : "    {Square} All cars") : "    {Square} Eligible only";
    if (settings()) hint += "    {Square} Filter / Sort";
    hint += "    {L2|F} Find";
    if (!query_.empty()) hint += "    {R2} Clear";
    menu_footer(ui, hint + "    {Triangle} Cancel");
}

void CarPages::render_cars(Ui& ui) {
    const auto& g = groups_[size_t(group_)];
    const auto& c = (*cars_)[size_t(car_)];
    const auto& p = ui.palette();
    auto palette = colors() ? side_->paints(c) : std::vector<PaintInfo>{};
    if (palette.empty()) palette.push_back({});
    const bool pad = ui.menu_device() == MenuDevice::Controller;
    const bool garage = c.garage >= 0;
    const int paint = garage ? 0 : std::clamp(paint_, 0, int(palette.size()) - 1);
    const bool favorite = !garage && side_->favorite(c);
    UiRect body = menu_body(ui);
    if (note_) body = menu_message(ui, body, note_(car_, paint_), true);
    UiRect list{body.x, body.y, body.w * .39f, body.h};
    if (paint_rows_) {
        const float h = 34;
        ui.fill(list.x, list.y, list.w, h, p.chrome);
        ui.label({list.x + 12, list.y, list.w - 95, h}, "Paint", 18, p.ink, 0, FontFace::Title);
        const auto counter = std::to_string(paint + 1) + " / " + std::to_string(palette.size());
        ui.label({list.right() - 80, list.y, 68, h}, counter, 14, p.muted, 1);
        list.y += h;
        list.h -= h;
        models_.draw(ui, list, int(palette.size()), [&](int i, UiRect r, bool active, bool held) {
            if (active || held) ui.selection(r, held);
            else ui.fill(r.x + 12, r.bottom() - 1, r.w - 20, 1, Color{166,187,225,50});
            const auto& chip = palette[size_t(i)];
            ui.fill(r.x + 12, r.y + r.h / 2 - 7, 26, 14, paint_color(chip));
            ui.frame(r.x + 12, r.y + r.h / 2 - 7, 26, 14, p.muted);
            ui.label({r.x + 50, r.y, r.w - 60, r.h}, paint_name(chip, i), 16, p.ink);
        }, false, picker_pitch(ui, list.h));
    } else {
        models_.draw(ui, list, int(g.cars.size()), [&](int i, UiRect r, bool active, bool held) {
            const auto& car = (*cars_)[size_t(g.cars[size_t(i)])];
            const auto stat = settings() ? row_stat(stats_[size_t(g.cars[size_t(i)])], settings()->order)
                                         : car.garage < 0 && side_->favorite(car) ? "*" : "";
            menu_row(ui, r, model_name(car, g.maker), stat, active, false, true, held);
        }, false, picker_pitch(ui, list.h));
    }

    UiRect sheet{list.right() + 4, body.y, body.right() - list.right() - 4, body.h};
    const float bar = ui.touch() ? 46.0f : 36.0f;
    const bool multi = !garage && palette.size() > 1;
    if (colors() && !paint_rows_) {
        const auto& chip = palette[size_t(paint)];
        sheet.h -= bar;
        const UiRect paint_bar{sheet.x, sheet.bottom(), sheet.w, bar};
        ui.fill(paint_bar.x, paint_bar.y, paint_bar.w, bar, p.panel);
        UiRect label = paint_bar;
        if (multi && pad) {
            const float width = Ui::measure("{Start} Paint", 15) + 17;
            ui.label({label.x + 10, label.y, width, bar}, "{Start} Paint", 15, p.muted);
            label.x += width;
            label.w -= width;
        } else if (multi) {
            const UiRect prev{label.x, label.y, bar, bar}, next{label.right() - bar, label.y, bar, bar};
            menu_button(ui, prev, "<", hovering(pointer_, prev));
            menu_button(ui, next, ">", hovering(pointer_, next));
            hits_.add(prev, kPrev);
            hits_.add(next, kNext);
            label = inset(label, bar);
            hits_.add(label, kPaint);
        }
        ui.fill(label.x + 10, label.y + bar / 2 - 9, 26, 18, paint_color(chip));
        ui.frame(label.x + 10, label.y + bar / 2 - 9, 26, 18, p.muted);
        const std::string counter = multi ? std::to_string(paint + 1) + " / " + std::to_string(palette.size()) : "";
        const float w = counter.empty() ? 0 : Ui::measure(counter, 14) + 17;
        ui.label({label.x + 46, label.y, label.w - w - 52, bar}, paint_name(chip, paint), 16, p.ink);
        ui.label({label.right() - w, label.y, w - 9, bar}, counter, 14, p.muted, 1);
    }

    const bool can_fav = !garage && side_->can_change_favorites();
    const float head = can_fav ? bar : 34;
    ui.fill(sheet.x, sheet.y, sheet.w, head, p.chrome);
    ui.label({sheet.x + 12, sheet.y, sheet.w - (can_fav ? 125 : 24), head}, model_name(c), 18, p.ink, 0, FontFace::Title);
    if (can_fav) {
        const UiRect r{sheet.right() - 104, sheet.y, 104, head};
        if (pad) {
            ui.label(inset(r, 5), favorite ? "{Select} Remove" : "{Select} Favorite", 14, p.muted, 0.5f);
        } else {
            menu_button(ui, r, favorite ? "Unfavorite" : "Favorite", hovering(pointer_, r));
            hits_.add(r, kToggleFavorite);
        }
    }
    sheet.y += head, sheet.h -= head;
    PickerStats live;
    if (!settings()) {
        live.details = side_->specs(c);
        std::erase_if(live.details, [](const auto& pair) { return pair.second.empty(); });
    }
    const auto& stats = settings() ? stats_[size_t(car_)] : live;
    const auto count = stats.categories.size() + stats.details.size();
    const float fact = 21;
    const float preview = std::max(78.0f, std::min(sheet.w * 0.5f, sheet.h - fact * float((count + 1) / 2) - 6));
    const float height = preview + fact * float((count + 1) / 2) + 6;
    facts_.layout(sheet, height, fact);
    {
        MenuClip clip(ui, sheet);
        const float top = sheet.y - facts_.offset();
        ui.fill(sheet.x, sheet.y, sheet.w, sheet.h, p.paper);
        ui.gradient({sheet.x, top, sheet.w, preview}, p.light, p.paper, true);
        if (top + preview > sheet.y) {
            const SDL_FRect dst{sheet.x + 6, top + 2, sheet.w - 12, preview - 4};
            if (!side_->draw_car(ui, dst, c, garage || !colors() ? c.paint : paint)) {
                // The miniature is a low-resolution disc icon, shown only
                // while the model loads or when 3D is unavailable.
                const float w = std::min(112.0f, dst.w), h = std::min(62.0f, dst.h);
                side_->car_icon(c, {dst.x + (dst.w - w) / 2, dst.y + (dst.h - h) / 2, w, h});
            }
        }
        for (size_t i = 0; i < count; ++i) {
            const auto& [key, value] = i < stats.categories.size() ? stats.categories[i] : stats.details[i - stats.categories.size()];
            const UiRect r{sheet.x + float(i % 2) * sheet.w / 2, top + preview + float(i / 2) * fact, sheet.w / 2, fact};
            const float part = std::min(Ui::measure(key, 14) + 15, r.w * 0.4f);
            ui.label({r.x + 9, r.y, part - 12, fact}, key, 14, p.faint);
            ui.label({r.x + part, r.y, r.w - part - 10, fact}, value, 15, p.text, 1);
        }
        facts_.draw(ui, true);
    }
    std::string hint = paint_rows_ ? "{Up/Down} Paint" : bikes() ? "{Up/Down} Bike" : "{Up/Down} Car";
    if (g.cars.size() > 10 || paint_rows_ > 10) hint += "    {L1}/{R1} Jump 10";
    if (multi && !paint_rows_) hint += "    {Left/Right} Paint";
    hint += bikes() ? "    {Cross} Use bike" : "    {Cross} Use car";
    const std::string parent = by_class_ ? "Classes" : "Makers";
    if (allowed_) hint += filtering() ? (bikes() ? "    {Square} All bikes" : "    {Square} All cars") : "    {Square} Eligible only";
    if (settings()) hint += "    {Square} Filter / Sort";
    hint += "    {L2|F} Find";
    if (!query_.empty()) hint += "    {R2} Clear";
    menu_footer(ui, hint + "    {Triangle} " + parent);
    if (paints_.active()) {
        std::vector<Color> chips;
        for (const auto& paint_info : palette) chips.push_back(paint_color(paint_info));
        paints_.draw(ui, chips);
    }
}

} // namespace gt3r
