// The car and course pages and the CPU cars' lineup of a game's own races (app/lobby_pickers.h).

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
    std::string out = s;
    bool start = true;
    for (char& c : out) {
        c = start ? char(std::toupper(u8(c))) : char(std::tolower(u8(c)));
        start = !std::isalnum(u8(c));
    }
    return out;
}

// GT3's strip scroll (menus §9.5): centred and still when it fits in 600 units, else
// the focused icon centred within the strip's ends.
float strip_target(int count, int focus, float step, float icon_w) {
    float total = float(count) * step - (step - icon_w);
    if (total <= 600) return 320 - total * 0.5f;
    float x = 320 - (float(focus) * step + icon_w * 0.5f);
    return std::clamp(x, 620 - total, 20.0f);
}

// The focused icon's pulse: 1.0 on a move, falling to 0.5 over 12 frames, repeating.
float pulse(int frames) { return 1.0f - float(frames % 12) / 24.0f; }

void fill_gradient(Ui& ui, float x, float y, float w, float h, Color top, Color bottom, int bands = 24) {
    for (int i = 0; i < bands; ++i) {
        float t = (float(i) + 0.5f) / float(bands);
        auto mix = [&](u8 a, u8 b) { return u8(float(a) + (float(b) - float(a)) * t + 0.5f); };
        float y0 = y + h * float(i) / float(bands), y1 = y + h * float(i + 1) / float(bands);
        ui.fill(x, y0, w, y1 - y0 + 0.5f,
                Color{mix(top.r, bottom.r), mix(top.g, bottom.g), mix(top.b, bottom.b), mix(top.a, bottom.a)});
    }
}

constexpr Color kStripBack{0, 0, 0, 150};

} // namespace

// "ASTON MARTIN", "aston_martin" -> "astonmartin".
std::string maker_key(const std::string& s) {
    std::string out;
    for (char c : s)
        if (std::isalnum(u8(c))) out.push_back(char(std::tolower(u8(c))));
    return out;
}

std::string PickerSide::maker_title(const std::string& maker) { return title_case(maker); }

// --- car picker ---

namespace {

// The car page's strip and paint column (menus §9.5).
constexpr float kStripStep = 55, kStripIconW = 51, kStripIconH = 27, kStripY = 272;
constexpr float kPaintX = 34, kPaintY = 120, kPaintPitch = 20;
constexpr float kTabsY = 24, kTabsH = 18;
// The group pages' tiles: 4 x 4 makers, 3 x 2 classes (the class logos are 250 x 130).
struct Grid {
    int cols, rows;
    float w, h, gap, y0;
    float x0() const { return (Ui::kWidth - (float(cols) * w + float(cols - 1) * gap)) / 2; }
};
constexpr Grid kMakerGrid{4, 4, 148, 56, 6, 48};
constexpr Grid kClassGrid{3, 2, 200, 116, 8, 50};

} // namespace

// Maker page: the garage first, then the makers by dealer region in GT Mode's order (Japan,
// USA, Germany, ...) and name; makers without a dealer last. Class page: the arcade class
// page's order, classes C, B, A, S, rally cars, then the garage. Only the allowed cars when
// filtering; groups left empty are dropped.
void CarPages::build_groups() {
    groups_.clear();
    auto listed = [&](size_t i) { return !filtering() || allowed_(int(i)); };
    Group garage{"", by_class_ ? "Garage" : "GARAGE", {}, -1, by_class_ ? 0 : -1};
    for (size_t i = 0; i < cars_->size(); ++i)
        if ((*cars_)[i].garage >= 0 && listed(i)) garage.cars.push_back(int(i));
    if (by_class_) {
        for (int k = 1; k <= side_->classes(); ++k) {
            Group g{"", side_->class_name(k), {}, -1, k};
            for (size_t i = 0; i < cars_->size(); ++i) {
                const PickerCar& c = (*cars_)[i];
                if (c.garage < 0 && c.arcade_class == k && listed(i)) g.cars.push_back(int(i));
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
        if (c.garage >= 0 || !c.arcade.empty() || !listed(i)) continue; // arcade cars: the class page
        std::string maker = printable(c.maker);
        while (!maker.empty() && maker.back() == ' ') maker.pop_back();
        if (maker.empty()) maker = "OTHER";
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

void CarPages::regroup() {
    build_groups();
    bool found = false;
    for (size_t g = 0; g < groups_.size() && !found; ++g)
        for (size_t k = 0; k < groups_[g].cars.size() && !found; ++k)
            if (groups_[g].cars[k] == car_) group_ = int(g), pos_ = int(k), found = true;
    if (!found) {
        in_group_ = false;
        group_ = std::clamp(group_, 0, std::max(0, int(groups_.size()) - 1));
        pos_ = 0;
    }
    if (groups_.empty()) in_group_ = false;
    group_scroll_ = 0;
    drag_pos_ = -1;
    if (in_group_) strip_x_ = strip_target(int(groups_[size_t(group_)].cars.size()), pos_, kStripStep, kStripIconW);
}

void CarPages::open(PickerSide& side, const std::vector<PickerCar>& cars, int selected, int paint,
                     std::function<std::string(int, int)> note, std::function<bool(int)> allowed) {
    side_ = &side;
    cars_ = &cars;
    note_ = std::move(note);
    allowed_ = std::move(allowed);
    car_ = std::clamp(selected, 0, std::max(0, int(cars.size()) - 1));
    paint_ = paint;
    from_groups_ = on_groups_button_ = false;
    pointer_.clear();
    wheel_ = 0;
    has_classes_ = std::any_of(cars.begin(), cars.end(), [](const PickerCar& c) { return c.arcade_class > 0; });
    if (!has_classes_) by_class_ = false;
    // Open at the car: on the page that lists it (this view, else the other one).
    in_group_ = true;
    regroup();
    if (!in_group_ && has_classes_) {
        by_class_ = !by_class_;
        in_group_ = true;
        regroup();
        if (!in_group_) { // on neither: the page left with tiles
            by_class_ = !by_class_;
            regroup();
            if (groups_.empty()) {
                by_class_ = !by_class_;
                regroup();
            }
        }
    }
    paint_y_ = float(paint_);
    pulse_ = 0;
}

void CarPages::enter_group(int g, int pos) {
    group_ = g;
    pos_ = pos;
    in_group_ = true;
    car_ = groups_[size_t(g)].cars[size_t(pos)];
    paint_ = 0;
    paint_y_ = 0;
    strip_x_ = strip_target(int(groups_[size_t(g)].cars.size()), pos, kStripStep, kStripIconW);
    pulse_ = 0;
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
    paint_ = 0; // each new car starts at its first paint
    pulse_ = 0;
    side_->sound("cursor");
}

void CarPages::set_paint(int paint) {
    const PickerCar& c = (*cars_)[size_t(car_)];
    int count = c.garage >= 0 ? 1 : int(side_->paints(c).size());
    int to = std::clamp(paint, 0, count - 1);
    if (to != paint_) paint_ = to, side_->sound("cursor");
    else side_->sound("disable");
}

CarPages::Result CarPages::footer_action(int which) {
    switch (which) {
    case kChoose:
        if (in_group_) {
            side_->sound("ok");
            return Result::Chosen;
        }
        if (!groups_.empty()) { // the focused group's cars, at the lobby's car when it is there
            side_->sound("ok");
            int pos = 0;
            for (size_t k = 0; k < groups_[size_t(group_)].cars.size(); ++k)
                if (groups_[size_t(group_)].cars[k] == car_) pos = int(k);
            int keep_paint = groups_[size_t(group_)].cars[size_t(pos)] == car_ ? paint_ : 0;
            enter_group(group_, pos);
            paint_ = keep_paint, paint_y_ = float(paint_);
            from_groups_ = true;
        }
        break;
    case kBack:
        side_->sound("cancel");
        if (!in_group_ || groups_.empty() || !from_groups_) return Result::Cancelled;
        in_group_ = false;
        break;
    case kGroups:
        side_->sound("ok");
        in_group_ = on_groups_button_ = false;
        break;
    case kToggleFavorite: { // (the car stays listed until the page is opened again)
        const PickerCar& c = (*cars_)[size_t(car_)];
        if (!in_group_ || c.garage >= 0 || !side_->can_change_favorites()) break;
        side_->set_favorite(c, !side_->favorite(c));
        side_->sound("ok");
        break;
    }
    case kSwitchView:
        if (!has_classes_) break;
        by_class_ = !by_class_;
        side_->sound("cursor");
        in_group_ = false;
        group_ = 0; // the other page from its first tile (or at the car)
        regroup();
        in_group_ = false; // the other page's tiles
        break;
    default: break;
    }
    return Result::None;
}

CarPages::Result CarPages::pointer_actions() {
    using K = PointerInput::Action::Kind;
    for (const PointerInput::Action& a : pointer_.take()) {
        if (a.kind == K::Back) return footer_action(kBack);
        if (a.kind == K::Wheel) {
            wheel_ += a.wheel;
            int steps = int(wheel_);
            wheel_ -= float(steps);
            if (!steps || groups_.empty()) continue;
            if (!in_group_) { // a row of tiles per step (wheel down: the next row)
                const Grid& gr = by_class_ ? kClassGrid : kMakerGrid;
                int to = std::clamp(group_ - steps * gr.cols, 0, int(groups_.size()) - 1);
                if (to != group_) group_ = to, side_->sound("cursor");
            } else if (a.x < kPaintX + 30 && a.y > kPaintY - 3 * kPaintPitch && a.y < kPaintY + 5 * kPaintPitch) {
                set_paint(paint_ - steps);
            } else {
                set_pos(pos_ - steps);
            }
            continue;
        }
        if (a.kind == K::Drag || a.kind == K::DragEnd) {
            if (!in_group_) { // drag the makers grid up/down: a row of tiles per step
                if (groups_.empty()) continue;
                const Grid& gr = by_class_ ? kClassGrid : kMakerGrid;
                if (drag_group_ < 0) drag_group_ = group_;
                int rows = int(std::lround((a.sy - a.y) / (gr.h + gr.gap)));
                int to = std::clamp(drag_group_ + rows * gr.cols, 0, int(groups_.size()) - 1);
                if (to != group_) group_ = to, side_->sound("cursor");
                if (a.kind == K::DragEnd) drag_group_ = -1;
                continue;
            }
            if (a.sx < kPaintX + 30 && a.sy > kPaintY - 3 * kPaintPitch && a.sy < kPaintY + 5 * kPaintPitch) {
                // drag the paint column up/down
                if (drag_paint_ < 0) drag_paint_ = paint_;
                int to = drag_paint_ + int(std::lround((a.sy - a.y) / kPaintPitch));
                if (to != paint_) set_paint(to);
                if (a.kind == K::DragEnd) drag_paint_ = -1;
                continue;
            }
            // along the strip: one car per step
            if (a.sy < kStripY - 6 || a.sy > kStripY + kStripIconH + 6) continue;
            if (drag_pos_ < 0) drag_pos_ = pos_;
            int to = std::clamp(drag_pos_ - int(std::lround((a.x - a.sx) / kStripStep)), 0,
                                int(groups_[size_t(group_)].cars.size()) - 1);
            if (to != pos_) set_pos(to);
            if (a.kind == K::DragEnd) drag_pos_ = -1;
            continue;
        }
        const HitArea* h = hits_.at(a.x, a.y);
        if (!h) continue;
        if (a.kind == K::Hover) { // fixed tiles follow a hovering pointer; the strip does not
            if (h->id == kTile && !in_group_ && h->arg != group_) group_ = h->arg, side_->sound("cursor");
            continue;
        }
        if (a.kind != K::Click) continue;
        switch (h->id) {
        case kTile:
            if (in_group_) break;
            if (a.finger && h->arg != group_) { // a finger: the first tap focuses
                group_ = h->arg;
                side_->sound("cursor");
                break;
            }
            group_ = h->arg;
            footer_action(kChoose);
            pointer_.clear();
            return Result::None; // a new page: its own areas
        case kSection:
            if (h->arg > 0 && on_section_) on_section_(h->arg);
            pointer_.clear();
            return Result::None;
        case kTab:
            if ((h->arg == 1) != by_class_) footer_action(kSwitchView);
            pointer_.clear();
            return Result::None;
        case kStrip:
            if (!in_group_) break;
            if (h->arg == pos_) return footer_action(kChoose); // a second click chooses
            set_pos(h->arg);
            break;
        case kStripArrow:
            if (in_group_) set_pos(pos_ + h->arg);
            break;
        case kPaint:
            if (in_group_) on_groups_button_ = false, set_paint(h->arg);
            break;
        case kFavoriteButton:
            if (in_group_) footer_action(kToggleFavorite);
            break;
        case kGroupsButton:
            footer_action(kGroups);
            pointer_.clear();
            return Result::None; // a new page: its own areas
        case kFooter: {
            Result r = footer_action(h->arg);
            pointer_.clear();
            return r;
        }
        default: break;
        }
    }
    return Result::None;
}

CarPages::Result CarPages::update() {
    const MenuInput& m = side_->menu();
    ++pulse_;
    if (Result r = pointer_actions(); r != Result::None) return r;
    if (m.pressed(PadButton::Square)) {
        // On a maker's cars Square makes the shown car a favorite (Johan, v7). There is
        // no allowed/all toggle anywhere: only allowed cars are ever listed.
        const bool fav_square = in_group_ && cars_ && car_ >= 0 && car_ < int(cars_->size()) &&
                                (*cars_)[size_t(car_)].garage < 0 && side_->can_change_favorites();
        if (fav_square) footer_action(kToggleFavorite);
    }
    if (!in_group_ && (m.pressed(PadButton::L1) || m.pressed(PadButton::R1))) footer_action(kSwitchView);
    if (groups_.empty()) {
        if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return footer_action(kBack);
        return Result::None;
    }
    if (!in_group_) {
        const Grid& gr = by_class_ ? kClassGrid : kMakerGrid;
        int n = int(groups_.size());
        int h = m.horizontal(), v = m.vertical();
        if (h || v) {
            int to = std::clamp(group_ + h + v * gr.cols, 0, n - 1);
            if (to != group_) group_ = to, side_->sound("cursor");
            else side_->sound("disable");
        }
        if (m.pressed(PadButton::Cross)) footer_action(kChoose);
        else if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) return footer_action(kBack);
        return Result::None;
    }
    int h = m.horizontal();
    if (m.pressed(PadButton::L1)) h = -10;
    if (m.pressed(PadButton::R1)) h = 10;
    if (h) on_groups_button_ = false, set_pos(pos_ + h);
    if (int v = m.vertical()) { // the button above the colours is one step up from the first
        if (on_groups_button_ ? v > 0 : v < 0 && paint_ <= 0) on_groups_button_ = !on_groups_button_, side_->sound("cursor");
        else if (on_groups_button_) side_->sound("disable");
        else set_paint(paint_ + v);
    }
    if (m.pressed(PadButton::Select)) footer_action(kToggleFavorite);
    if (m.pressed(PadButton::Cross)) return footer_action(on_groups_button_ ? kGroups : kChoose);
    if (m.pressed(PadButton::Triangle)) return footer_action(kBack);
    if (m.pressed(PadButton::Circle)) return footer_action(from_groups_ ? kBack : kGroups);
    return Result::None;
}

void CarPages::render(Ui& ui) {
    hits_.clear();
    if (!cars_ || cars_->empty()) {
        ui.clear();
        ui.header("CAR SELECT", "");
        ui.text_center(150, "No cars", colors::kBad);
        footer_actions(ui, "", {{"{Triangle}: back", kBack}}, hits_, kFooter, pointer_);
        return;
    }
    if (in_group_ && !groups_.empty()) render_cars(ui);
    else render_groups(ui);
}

// The Makers / Classes tabs. (No allowed-cars switch: only allowed cars are listed.)
void CarPages::render_tabs(Ui& ui, float y) {
    float x = 12;
    for (size_t t = 0; t < section_labels_.size(); ++t) { // the old sections, Makers first (this page)
        // Compact tabs: all eight share the row.
        const UiRect r{x, y, Ui::text_width(section_labels_[t]) + 10, kTabsH};
        ui.fill_round(r.x, r.y, r.w, r.h, 4, t == 0 ? colors::kHighlight : Color{30, 33, 44, 230});
        if (t == 0) ui.frame_round(r.x, r.y, r.w, r.h, 4, 1, colors::kAccent);
        else if (hovering(pointer_, r)) ui.frame_round(r.x, r.y, r.w, r.h, 4, 1, colors::kOutline);
        ui.text_center_in(r.x, r.w, r.y + 5, section_labels_[t], t == 0 ? colors::kAccent : colors::kText);
        hits_.add(r, kSection, int(t));
        x += r.w + 3;
    }
    if (!section_labels_.empty()) x += 2;
    for (int t = 0; t < 2 && has_classes_; ++t) {
        const char* label = t ? "Classes" : "Makers";
        const bool active = (t == 1) == by_class_;
        const UiRect r{x, y, ui.tab_width(label), kTabsH};
        ui.tab(r.x, r.y, r.h, label, active, !active && hovering(pointer_, r));
        hits_.add(r, kTab, t);
        x += r.w + 4;
    }
    if (has_classes_) ui.text(x + 6, y + 5, "L1/R1", colors::kDim);
}

void CarPages::render_groups(Ui& ui) {
    ui.clear();
    fill_gradient(ui, 0, 20, Ui::kWidth, Ui::kHeight - 36, Color{24, 28, 40}, Color{8, 9, 12});
    ui.header("CAR SELECT", by_class_ ? "Choose a class" : "Choose a maker");
    render_tabs(ui, kTabsY);
    std::vector<FooterAction> foot;
    if (!groups_.empty()) foot.push_back({"{Cross}: its cars", kChoose});
    if (has_classes_) foot.push_back({by_class_ ? "{L1}/{R1}: makers" : "{L1}/{R1}: classes", kSwitchView});
    foot.push_back({"{Triangle}: back", kBack});
    if (groups_.empty()) {
        if (!filtering()) {
            ui.text_center(130, "No cars here.", colors::kText);
        } else {
            ui.text_center(130, by_class_ ? "No class car meets this lobby's rules." : "No maker's car meets this lobby's rules.",
                           colors::kText);
            if (has_classes_)
                ui.text_center(146, by_class_ ? "Try the makers ({L1}/{R1})." : "Try the classes ({L1}/{R1}).",
                               colors::kDim);
        }
        footer_actions(ui, "", foot, hits_, kFooter, pointer_);
        return;
    }
    const Grid& gr = by_class_ ? kClassGrid : kMakerGrid;
    int row = group_ / gr.cols;
    if (row < group_scroll_) group_scroll_ = row;
    if (row >= group_scroll_ + gr.rows) group_scroll_ = row - gr.rows + 1;
    for (int i = group_scroll_ * gr.cols; i < int(groups_.size()) && i < (group_scroll_ + gr.rows) * gr.cols; ++i) {
        const Group& g = groups_[size_t(i)];
        const float x = gr.x0() + float(i % gr.cols) * (gr.w + gr.gap);
        const float y = gr.y0 + float(i / gr.cols - group_scroll_) * (gr.h + gr.gap);
        const bool f = i == group_;
        ui.fill_round(x, y, gr.w, gr.h, 6, f ? Color{58, 64, 92} : Color{30, 33, 44, 230});
        if (f) ui.frame_round(x, y, gr.w, gr.h, 6, 2, colors::kAccent);
        hits_.add({x, y, gr.w, gr.h}, kTile, i);
        std::string count = std::to_string(g.cars.size()) + (g.cars.size() == 1 ? " car" : " cars");
        if (by_class_) { // the class page's logo, its name and count under it
            if (!side_->class_logo(g.cls, SDL_FRect{x + 8, y + 6, gr.w - 16, gr.h - 30}, f ? 1.0f : 0.75f))
                ui.text_big(x + (gr.w - Ui::text_width(g.title, 2)) / 2, y + 36, g.title, 2, f ? colors::kAccent : colors::kText);
            ui.text_center_in(x, gr.w, y + gr.h - 20, g.title + "  -  " + count, f ? colors::kAccent : colors::kDim);
            continue;
        }
        if (!g.maker.empty() && !side_->maker_flag(g.maker, SDL_FRect{x + 5, y + 4, 18, 12}, f ? 1.0f : 0.85f))
            side_->region_flag(g.region, SDL_FRect{x + 5, y + 4, 18, 12}, f ? 1.0f : 0.7f);
        SDL_FRect logo{x + 22, y + 4, gr.w - 44, gr.h - 19};
        bool drawn = !g.maker.empty() && side_->maker_logo(g.maker, logo, f ? 1.0f : 0.8f);
        if (!drawn) {
            std::string t = Ui::clip(g.title, gr.w - 12);
            float tw = Ui::text_width(t, 2);
            if (tw <= gr.w - 12) ui.text_big(x + (gr.w - tw) / 2, y + 13, t, 2, f ? colors::kAccent : colors::kText);
            else ui.text_center_in(x, gr.w, y + 17, t, f ? colors::kAccent : colors::kText);
        }
        if (g.maker.empty()) count = side_->garage_of() + ", " + count;
        else if (drawn) count = g.title + "  -  " + count; // makers may share a logo (two "Chevrolet")
        ui.text_center_in(x, gr.w, y + gr.h - 13, count, colors::kDim);
    }
    int rows = (int(groups_.size()) + gr.cols - 1) / gr.cols;
    if (rows > gr.rows) {
        UiRect view{Ui::kWidth - 8, gr.y0, 4, float(gr.rows) * (gr.h + gr.gap) - gr.gap};
        ui.scrollbar(view, float(rows) * (gr.h + gr.gap), float(group_scroll_) * (gr.h + gr.gap));
    }
    group_ = std::clamp(group_, 0, int(groups_.size()) - 1);
    ui.text_center(gr.y0 + float(gr.rows) * (gr.h + gr.gap) + 2, groups_[size_t(group_)].title, colors::kAccent);
    footer_actions(ui, "{Arrows}: choose  drag: scroll  {L2}/{R2}: sections", foot, hits_, kFooter, pointer_);
}

void CarPages::render_cars(Ui& ui) {
    if (groups_.empty()) return render_groups(ui);
    group_ = std::clamp(group_, 0, int(groups_.size()) - 1);
    const Group& g = groups_[size_t(group_)];
    if (g.cars.empty()) return render_groups(ui);
    pos_ = std::clamp(pos_, 0, int(g.cars.size()) - 1);
    car_ = g.cars[size_t(pos_)];
    const PickerCar& c = (*cars_)[size_t(car_)];
    ui.clear();
    // The showroom: a dark backdrop with a lit floor.
    fill_gradient(ui, 0, 20, Ui::kWidth, 200, Color{30, 34, 48}, Color{58, 62, 76});
    fill_gradient(ui, 0, 220, Ui::kWidth, Ui::kHeight - 236, Color{40, 42, 52}, Color{10, 10, 14});
    ui.header("CAR SELECT", g.title);

    std::vector<PaintInfo> pal = side_->paints(c);
    int paint = c.garage >= 0 ? c.paint : std::clamp(paint_, 0, int(pal.size()) - 1);
    side_->draw_car(SDL_FRect{70, 40, 430, 222}, c, paint);

    // Name and maker (an arcade car: its class's logo).
    std::string name = c.name.rfind("Garage: ", 0) == 0 ? c.name.substr(8) : c.name;
    if (!side_->maker_logo(c.maker, SDL_FRect{12, 24, 96, 32}))
        ui.text(16, 34, side_->maker_title(c.maker), colors::kDim);
    ui.text_big(118, 28, Ui::clip(name, 500), 2, colors::kText);

    // Paint column (menus §9.5: the current paint, up to two slots above and four below), eased.
    paint_y_ += (float(c.garage >= 0 ? 0 : paint) - paint_y_) * 0.3f;
    {
        int n = c.garage >= 0 ? 1 : int(pal.size());
        int cur = c.garage >= 0 ? 0 : paint;
        for (int i = 0; i < n; ++i) {
            float off = float(i) - paint_y_;
            if (off < -2.5f || off > 4.5f) continue;
            float y = kPaintY + off * kPaintPitch;
            float a = off < -1.5f || off > 3.5f ? 0.4f : 1.0f;
            u32 rgb = c.garage >= 0 ? pal[0].rgb : pal[size_t(i)].rgb;
            float sz = i == cur ? 16.0f : 12.0f;
            Color k{u8(rgb), u8(rgb >> 8), u8(rgb >> 16), u8(255 * a)};
            if (i == cur) ui.fill_round(kPaintX - sz / 2 - 2, y - sz / 2 - 2, sz + 4, sz + 4, 3, on_groups_button_ ? colors::kOutline : colors::kAccent);
            ui.fill_round(kPaintX - sz / 2 - 1, y - sz / 2 - 1, sz + 2, sz + 2, 2, Color{0, 0, 0, u8(255 * a)});
            ui.fill_round(kPaintX - sz / 2, y - sz / 2, sz, sz, 2, k);
            if (c.garage < 0) hits_.add({kPaintX - 10, y - kPaintPitch / 2, 20, kPaintPitch}, kPaint, i);
        }
        // No ^/v arrow sliders: drag the paint column (touch is fixed).
        std::string pname = pal[size_t(c.garage >= 0 ? 0 : cur)].name;
        std::string line = c.garage >= 0 ? "the garage car's own paint"
                                         : std::to_string(cur + 1) + " / " + std::to_string(n);
        if (!pname.empty()) ui.text(14, 238, Ui::clip(pname, 220), colors::kText);
        ui.text(14, 250, line, colors::kDim);
    }
    // The way to the maker or class page, above the colours.
    {
        const UiRect r{12, 56, 72, 18};
        ui.button(r, by_class_ ? "< Classes" : "< Makers", on_groups_button_ || hovering(pointer_, r), false);
        hits_.add({r.x - 4, r.y - 4, r.w + 8, r.h + 8}, kGroupsButton);
    }

    // A favorite: a button lit while it is one, where the player's favorites can change; else a mark.
    if (c.garage < 0) {
        const bool fav = side_->favorite(c);
        if (side_->can_change_favorites()) {
            const UiRect r{508, 44, 116, 18};
            ui.button(r, fav ? "{Square}: Favorite" : "{Square}: Add favorite", hovering(pointer_, r), false, fav);
            hits_.add({r.x - 2, r.y - 2, r.w + 4, r.h + 4}, kFavoriteButton);
        } else if (fav) {
            ui.text(512, 48, "Favorite", colors::kAccent);
        }
    }

    // Informations: the Spec II panel (side_->draw_info), else the sparse specs lines.
    if (!side_->draw_info(ui, c, SDL_FRect{504, 64, 128, 198})) {
        float x = 512, y = 70;
        for (const auto& [label, value] : side_->specs(c)) {
            if (value.empty()) continue;
            ui.text(x, y, label, colors::kDim);
            ui.text(x, y + 11, Ui::clip(value, 120), colors::kText);
            y += 27;
        }
    }

    // The icon strip.
    int n = int(g.cars.size());
    strip_x_ += (strip_target(n, pos_, kStripStep, kStripIconW) - strip_x_) * 0.3f;
    ui.fill(0, kStripY - 5, Ui::kWidth, kStripIconH + 10, kStripBack);
    SDL_Rect clip{20, int(kStripY - 4), 600, int(kStripIconH + 8)};
    SDL_SetRenderClipRect(side_->renderer(), &clip);
    for (int i = 0; i < n; ++i) {
        float x = strip_x_ + float(i) * kStripStep;
        if (x + kStripIconW < 20 || x > 620) continue;
        const PickerCar& e = (*cars_)[size_t(g.cars[size_t(i)])];
        bool f = i == pos_;
        float bright = f ? pulse(pulse_) * 0.4f + 0.6f : 0.7f;
        SDL_FRect d{x, kStripY, kStripIconW, kStripIconH};
        if (!side_->car_icon(e, d, 1, bright)) {
            ui.fill_round(x, kStripY, kStripIconW, kStripIconH, 3, Color{50, 54, 70});
            std::string nm = e.name.rfind("Garage: ", 0) == 0 ? e.name.substr(8) : e.name;
            ui.text_center_in(x, kStripIconW, kStripY + 9, Ui::clip(nm, kStripIconW - 4), f ? colors::kAccent : colors::kDim);
        }
        if (f) ui.frame_round(x - 2, kStripY - 2, kStripIconW + 4, kStripIconH + 4, 3, 1, colors::kAccent);
        else if (hovering(pointer_, {x, kStripY, kStripIconW, kStripIconH}))
            ui.frame_round(x - 2, kStripY - 2, kStripIconW + 4, kStripIconH + 4, 3, 1, colors::kOutline);
        const float x0 = std::max(x, 20.0f), x1 = std::min(x + kStripIconW, 620.0f);
        if (x1 > x0) hits_.add({x0, kStripY - 2, x1 - x0, kStripIconH + 4}, kStrip, i);
    }
    SDL_SetRenderClipRect(side_->renderer(), nullptr);
    // No < > arrow sliders: drag the strip (touch is fixed).
    std::string note = note_ ? note_(car_, paint) : "";
    if (!note.empty()) ui.text_center(kStripY + 38, Ui::clip(note, 600), colors::kBad);
    else ui.text_center(kStripY + 38, std::to_string(pos_ + 1) + " / " + std::to_string(n), colors::kDim);
    std::vector<FooterAction> foot{{"{Cross}: choose", kChoose}};
    if (c.garage < 0 && side_->can_change_favorites())
        foot.push_back({"{Square}: favorite", kToggleFavorite});
    const char* groups = by_class_ ? "classes" : "makers";
    if (!from_groups_) foot.push_back({std::string("{Circle}: ") + groups, kGroups});
    foot.push_back({from_groups_ ? std::string("{Triangle}: ") + groups : std::string("{Triangle}: back"), kBack});
    footer_actions(ui, "{Left/Right}: car ({L1}/{R1}: x10)  {Up/Down}: paint  drag strip/paint: scroll", foot, hits_, kFooter, pointer_);
}

// --- course picker ---

void CoursePages::open(PickerSide& side, const std::vector<PickerCourse>& courses, int selected,
                       std::function<u32(const std::string&)> length_m) {
    side_ = &side;
    courses_ = &courses;
    length_m_ = std::move(length_m);
    sel_ = std::clamp(selected, 0, std::max(0, int(courses.size()) - 1));
    prev_ = -1;
    strip_x_ = strip_target(int(courses.size()), sel_, 59, 55);
    pulse_ = 0;
    fade_ = 100;
    drag_sel_ = -1;
    wheel_ = 0;
    pointer_.clear();
}

void CoursePages::select(int to) {
    int n = courses_ ? int(courses_->size()) : 0;
    if (!n) return;
    to = std::clamp(to, 0, n - 1);
    if (to != sel_) {
        prev_ = sel_;
        sel_ = to;
        pulse_ = fade_ = 0;
        side_->sound("cursor");
    } else {
        side_->sound("disable");
    }
}

CoursePages::Result CoursePages::update() {
    const MenuInput& m = side_->menu();
    ++pulse_, ++fade_;
    int n = courses_ ? int(courses_->size()) : 0;
    using K = PointerInput::Action::Kind;
    for (const PointerInput::Action& a : pointer_.take()) {
        if (a.kind == K::Back) {
            side_->sound("cancel");
            return Result::Cancelled;
        }
        if (a.kind == K::Wheel) {
            wheel_ += a.wheel;
            int steps = int(wheel_);
            wheel_ -= float(steps);
            if (steps) select(sel_ - steps);
            continue;
        }
        if (a.kind == K::Drag || a.kind == K::DragEnd) { // along the strip (or anywhere above it)
            if (drag_sel_ < 0) drag_sel_ = sel_;
            int to = std::clamp(drag_sel_ - int(std::lround((a.x - a.sx) / 59.0f)), 0, std::max(0, n - 1));
            if (to != sel_) select(to);
            if (a.kind == K::DragEnd) drag_sel_ = -1;
            continue;
        }
        const HitArea* h = a.kind == K::Click ? hits_.at(a.x, a.y) : nullptr;
        if (!h) continue;
        if (h->id == kStrip) {
            if (h->arg != sel_) select(h->arg);
            else if (n) { // a second click chooses
                side_->sound("ok");
                return Result::Chosen;
            }
        } else if (h->id == kStripArrow) {
            select(sel_ + h->arg);
        } else if (h->id == kFooter) {
            side_->sound(h->arg ? "cancel" : "ok");
            if (h->arg || n) return h->arg ? Result::Cancelled : Result::Chosen;
        }
    }
    int h = m.horizontal();
    if (m.pressed(PadButton::L1)) h = -10;
    if (m.pressed(PadButton::R1)) h = 10;
    if (h && n) select(sel_ + h);
    if (m.pressed(PadButton::Cross) && n) {
        side_->sound("ok");
        return Result::Chosen;
    }
    if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) {
        side_->sound("cancel");
        return Result::Cancelled;
    }
    return Result::None;
}

void CoursePages::render(Ui& ui) {
    hits_.clear();
    ui.clear();
    int n = courses_ ? int(courses_->size()) : 0;
    if (!n) {
        ui.header("COURSE SELECT", "");
        ui.text_center(150, "No courses", colors::kBad);
        footer_actions(ui, "", {{"{Triangle}: back", 1}}, hits_, kFooter, pointer_);
        return;
    }
    const PickerCourse& c = (*courses_)[size_t(sel_)];
    // The course's still behind everything; the previous one fades out over a few frames.
    const SDL_FRect screen{0, 0, Ui::kWidth, Ui::kHeight};
    float t = std::clamp(float(fade_) / 12.0f, 0.0f, 1.0f);
    if (prev_ >= 0 && t < 1) side_->course_still((*courses_)[size_t(prev_)].label, screen, true, 1);
    if (!side_->course_still(c.label, screen, true, t))
        fill_gradient(ui, 0, 0, Ui::kWidth, Ui::kHeight, Color{24, 28, 40, u8(255 * t)}, Color{8, 9, 12, u8(255 * t)});
    fill_gradient(ui, 0, 20, Ui::kWidth, 90, Color{0, 0, 0, 150}, Color{0, 0, 0, 0});
    fill_gradient(ui, 0, 200, Ui::kWidth, 70, Color{0, 0, 0, 0}, Color{0, 0, 0, 170});
    ui.header("COURSE SELECT", hint_);

    // Logo (or the name) at the top left, the map at the right.
    float slide = (1 - t) * 24;
    if (!side_->course_logo(c.label, SDL_FRect{14 - slide, 26, 240, 80}, t))
        ui.text_big(20 - slide, 44, Ui::clip(c.name, 400), 3, colors::kText);
    {
        SDL_FRect box{456 + slide, 28, 168, 126};
        ui.fill_round(box.x, box.y, box.w, box.h, 6, Color{0, 0, 0, u8(140 * t)});
        if (!side_->course_map(c.label, SDL_FRect{box.x + 6, box.y + 6, box.w - 12, box.h - 12}, t))
            ui.text_center_in(box.x, box.w, box.y + box.h / 2 - 4, "no map", colors::kDim);
    }
    // Name and length.
    {
        Color k = colors::kText;
        k.a = u8(255 * t);
        ui.fill_round(14, 214, 380, 40, 6, Color{0, 0, 0, u8(150 * t)});
        ui.text(24, 222, Ui::clip(c.name, 360), k);
        u32 m = length_m_ ? length_m_(c.label) : 0;
        if (m) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "Length %.3f km  (%.3f miles)", double(m) / 1000.0, double(m) / 1609.344);
            ui.text(24, 238, buf, colors::kDim);
        } else {
            ui.text(24, 238, c.label.rfind("r_", 0) == 0 ? "Reverse layout" : " ", colors::kDim);
        }
    }

    // The icon strip.
    constexpr float kStep = 59, kIconW = 55, kIconH = 42, kY = 266;
    strip_x_ += (strip_target(n, sel_, kStep, kIconW) - strip_x_) * 0.3f;
    ui.fill(0, kY - 5, Ui::kWidth, kIconH + 10, kStripBack);
    SDL_Rect clip{20, int(kY - 4), 600, int(kIconH + 8)};
    SDL_SetRenderClipRect(side_->renderer(), &clip);
    for (int i = 0; i < n; ++i) {
        float x = strip_x_ + float(i) * kStep;
        if (x + kIconW < 20 || x > 620) continue;
        const PickerCourse& e = (*courses_)[size_t(i)];
        bool f = i == sel_;
        if (!side_->course_icon(e.label, SDL_FRect{x, kY, kIconW, kIconH}, f ? 1.0f : 0.7f)) {
            ui.fill_round(x, kY, kIconW, kIconH, 3, Color{50, 54, 70});
            std::vector<std::string> lines = Ui::wrap(e.name, kIconW - 4);
            for (size_t l = 0; l < lines.size() && l < 3; ++l)
                ui.text_center_in(x, kIconW, kY + 4 + float(l) * 12, lines[l], f ? colors::kAccent : colors::kDim);
        }
        if (f) {
            ui.frame_round(x - 2, kY - 2, kIconW + 4, kIconH + 4, 3, 1, colors::kAccent);
            Color glow{255, 255, 255, u8(70 * (pulse(pulse_) - 0.5f) * 2)};
            ui.fill(x, kY, kIconW, kIconH, glow);
        } else if (hovering(pointer_, {x, kY, kIconW, kIconH})) {
            ui.frame_round(x - 2, kY - 2, kIconW + 4, kIconH + 4, 3, 1, colors::kOutline);
        }
        const float x0 = std::max(x, 20.0f), x1 = std::min(x + kIconW, 620.0f);
        if (x1 > x0) hits_.add({x0, kY - 2, x1 - x0, kIconH + 4}, kStrip, i);
    }
    SDL_SetRenderClipRect(side_->renderer(), nullptr);
    if (sel_ > 0) {
        ui.text(6, kY + 17, "<", colors::kAccent);
        hits_.add({0, kY - 4, 20, kIconH + 8}, kStripArrow, -1);
    }
    if (sel_ + 1 < n) {
        ui.text_right(Ui::kWidth - 6, kY + 17, ">", colors::kAccent);
        hits_.add({Ui::kWidth - 20, kY - 4, 20, kIconH + 8}, kStripArrow, 1);
    }
    footer_actions(ui, "{Left/Right}: course ({L1}/{R1}: x10)", {{"{Cross}: choose", 0}, {back_, 1}}, hits_,
                   kFooter, pointer_);
}

} // namespace gt3r
