#include "app/vehicle_catalog.h"
#include "app/overlay_draw.h"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_stdinc.h>

#include <cmath>
#include <numeric>

namespace gt3r {

namespace {
using Sort = VehicleCatalog::Sort;
const char* sort_name(Sort s) {
    static constexpr const char* names[]{"Maker", "Name", "Year", "Power", "Weight", "Price"};
    return names[int(s)];
}

std::string model_name(const VehicleRecord& r) {
    std::string_view name = r.model;
    if (!r.maker.empty() && name.size() > r.maker.size() + 1 && name[r.maker.size()] == ' ' &&
        SDL_strncasecmp(r.model.c_str(), r.maker.c_str(), r.maker.size()) == 0)
        name.remove_prefix(r.maker.size() + 1);
    if (r.year >= 1000 && name.size() > 4 && name[name.size()-4] == ' ' && name[name.size()-3] == '\'' &&
        name.substr(name.size()-2) == std::to_string(r.year).substr(2, 2))
        name.remove_suffix(4);
    return std::string(name);
}

bool matches(const VehicleRecord& r, const std::string& query) {
    if (query.empty()) return true;
    const std::string full = r.maker + " " + r.model + (r.year ? " " + std::to_string(r.year) : "");
    return SDL_strcasestr(full.c_str(), query.c_str()) != nullptr;
}
} // namespace

std::string catalog_unit(std::string value, std::string_view unit) {
    if (!unit.empty()) {
        const auto i = value.find(unit);
        if (i != std::string::npos && i > 0 && value[i-1] >= '0' && value[i-1] <= '9') value.insert(i, " ");
    }
    return value;
}

VehicleCatalog::~VehicleCatalog() { close_search(); }

void VehicleCatalog::load(std::vector<VehicleRecord> records, Edition edition, std::string unit) {
    records_ = std::move(records);
    edition_ = edition;
    unit_ = std::move(unit);
    sorts_.clear();
    if (edition != Edition::Prologue) sorts_.push_back(Sort::Maker);
    sorts_.push_back(Sort::Name);
    if (std::any_of(records_.begin(), records_.end(), [](const auto& r) { return r.year > 0; })) sorts_.push_back(Sort::Year);
    sorts_.push_back(Sort::Power);
    sorts_.push_back(Sort::Weight);
    if (edition == Edition::Cars) sorts_.push_back(Sort::Price);
    sort_ = sorts_.front();
    selected_source_.reset();
    reindex();
}

void VehicleCatalog::filter(std::string query) {
    query_ = std::move(query);
    reindex();
}

void VehicleCatalog::sort(Sort order, bool reverse) {
    sort_ = order;
    reverse_ = reverse;
    reindex();
}

std::optional<size_t> VehicleCatalog::source() const {
    return order_.empty() ? std::nullopt : selected_source_;
}

void VehicleCatalog::reindex() {
    order_.clear();
    for (size_t i = 0; i < records_.size(); ++i)
        if (matches(records_[i], query_)) order_.push_back(i);
    std::stable_sort(order_.begin(), order_.end(), [&](size_t i, size_t j) {
        const auto& a = records_[reverse_ ? j : i];
        const auto& b = records_[reverse_ ? i : j];
        switch (sort_) {
        case Sort::Maker: if (a.maker != b.maker) return a.maker < b.maker; break;
        case Sort::Year: if (a.year != b.year) return a.year < b.year; break;
        case Sort::Power: if (a.power != b.power) return a.power > b.power; break;
        case Sort::Weight: if (a.weight != b.weight) return a.weight < b.weight; break;
        case Sort::Price: if (a.price != b.price) return a.price > b.price; break;
        case Sort::Name: break;
        }
        if (a.model != b.model) return a.model < b.model;
        return a.year < b.year;
    });
    int pos = 0;
    for (size_t i = 0; i < order_.size(); ++i)
        if (record(int(i)).source == selected_source_) pos = int(i);
    list_.jump(0);
    other_list_.jump(0);
    choose(pos, true);
    if (order_.empty()) sheet_ = focus_sheet_ = false;
}

void VehicleCatalog::choose(int i, bool follow) {
    if (order_.empty()) return;
    selected_ = std::clamp(i, 0, int(order_.size()) - 1);
    if (selected_source_ != record(selected_).source) {
        selected_source_ = record(selected_).source;
        body_.jump(0);
        status.clear();
    }
    follow_ = follow;
}

void VehicleCatalog::turn(int delta) {
    if (!tabs()) return;
    tab_ = Tab((int(tab_) + delta + tabs()) % tabs());
    body_.jump(0);
}

void VehicleCatalog::event(const SDL_Event& e) {
    if (keyboard_.is_open()) {
        if (e.type == SDL_EVENT_TEXT_INPUT || e.type == SDL_EVENT_KEY_DOWN) {
            typing_ = true;
            if (typed_ == TextKeyboard::Result::None) typed_ = text_field_event(e, edit_, false);
        }
        return;
    }
    if (e.type != SDL_EVENT_KEY_DOWN || e.key.repeat || options_.active()) return;
    switch (e.key.scancode) {
    case SDL_SCANCODE_S: shortcut_ = Order; break;
    case SDL_SCANCODE_F: case SDL_SCANCODE_SLASH: shortcut_ = Search; break;
    case SDL_SCANCODE_PAGEUP: jump_ = -10; break;
    case SDL_SCANCODE_PAGEDOWN: jump_ = 10; break;
    default: break;
    }
}

void VehicleCatalog::open_search(SDL_Window* window) {
    window_ = window;
    edit_ = query_;
    typed_ = TextKeyboard::Result::None;
    keyboard_.open(bikes() ? "Find a bike" : "Find a car", "Search", false);
    start_text_input(window, true);
}

void VehicleCatalog::close_search() {
    if (window_) stop_text_input(std::exchange(window_, nullptr));
    keyboard_.close();
}

void VehicleCatalog::cancel() {
    pressed_ = -1;
    list_.stop();
    body_.stop();
    close_search();
}

bool VehicleCatalog::clickable(float x, float y) const {
    if (keyboard_.is_open()) return keyboard_.clickable(x, y);
    return options_.active() || hits_.at(x, y);
}

void VehicleCatalog::show_sort() {
    std::vector<std::string> names;
    int at = 0;
    for (Sort s : sorts_) {
        if (s == sort_) at = int(names.size());
        names.emplace_back(sort_name(s));
    }
    names.emplace_back(reverse_ ? "Restore default direction" : "Reverse order");
    popup_ = Popup::Sort;
    options_.open("Sort by", std::move(names), at);
}

VehicleCatalog::Result VehicleCatalog::activate(int action, int arg, SDL_Window* window) {
    toolbar_ = 0;
    switch (action) {
    case Back:
        if (sheet_ || focus_sheet_) sheet_ = focus_sheet_ = false;
        else return Result::Back;
        break;
    case Search: open_search(window); break;
    case Clear: filter({}); break;
    case Order: show_sort(); break;
    case Layout:
        index_ = !index_;
        focus_sheet_ = sheet_ = false;
        break;
    case Prev: choose(selected_ - 1, true); break;
    case Next: choose(selected_ + 1, true); break;
    case Entry:
        choose(arg, false);
        if (!split()) sheet_ = true;
        focus_sheet_ = false;
        break;
    case Section: turn(arg - int(tab_)); break;
    case Export: {
        std::vector<std::string> labels;
        for (const auto& a : actions) labels.push_back(a.label);
        popup_ = Popup::Actions;
        options_.open("Export", std::move(labels));
        break;
    }
    case Inspect: return Result::Inspect;
    case Ride: return Result::Ride;
    case Paint: return can_paint() ? Result::Paint : Result::None;
    default: break;
    }
    return Result::None;
}

VehicleCatalog::Result VehicleCatalog::update(SDL_Window* window, const MenuInput& m, const std::vector<MenuAction>& pointer, double dt) {
    list_.tick(dt);
    body_.tick(dt);
    if (keyboard_.is_open()) {
        using R = TextKeyboard::Result;
        R r = std::exchange(typed_, R::None);
        if (r == R::None) r = keyboard_.update(typing_ ? MenuInput{} : m, pointer, edit_);
        typing_ = false;
        if (r != R::None) {
            if (r == R::Done) filter(edit_);
            close_search();
        }
        return Result::None;
    }
    if (options_.active()) {
        const int i = options_.update(m, pointer, dt);
        if (i >= 0) {
            if (popup_ == Popup::Sort) {
                if (i == int(sorts_.size())) sort(sort_, !reverse_);
                else sort(sorts_[size_t(i)], false);
            } else if (i < int(actions.size())) return actions[size_t(i)].result;
        }
        return Result::None;
    }
    for (const MenuAction& a : pointer) {
        using K = MenuAction::Kind;
        if (a.kind == K::Back) return activate(Back, 0, window);
        const bool list = !sheet_ && list_.input(a);
        const bool detail = (sheet_ || split()) && body_.input(a);
        if (a.kind == K::Drag || a.kind == K::DragEnd || list || detail) pressed_ = -1;
        if (list || detail) continue;
        const auto* h = hits_.at(a.x, a.y);
        if (a.kind == K::Press && h && h->id == Entry) pressed_ = h->arg;
        if (a.kind == K::Click) {
            const int held = std::exchange(pressed_, -1);
            if (h && (h->id != Entry || held < 0 || held == h->arg)) return activate(h->id, h->arg, window);
        }
    }
    const int shortcut = std::exchange(shortcut_, 0), jump = std::exchange(jump_, 0);
    if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) {
        if (toolbar_) toolbar_ = 0;
        else return activate(Back, 0, window);
        return Result::None;
    }
    if (busy || records_.empty()) return Result::None;
    if (shortcut) return activate(shortcut, 0, window);
    if (m.pressed(PadButton::L2)) return activate(Search, 0, window);
    if (m.pressed(PadButton::Square)) return activate(Order, 0, window);
    if (toolbar_ && !toolbar_keys_.empty()) {
        toolbar_ = std::clamp(toolbar_ + m.horizontal(), 1, int(toolbar_keys_.size()));
        if (m.vertical() > 0) toolbar_ = 0;
        else if (m.pressed(PadButton::Cross)) return activate(toolbar_keys_[size_t(toolbar_ - 1)], 0, window);
        return Result::None;
    }
    if (order_.empty()) {
        if (m.pressed(PadButton::Cross)) return activate(Clear, 0, window);
        if (m.vertical() < 0) toolbar_ = 1;
        return Result::None;
    }
    const int shoulder = m.pressed(PadButton::L1) ? -1 : m.pressed(PadButton::R1) ? 1 : 0;
    if (m.pressed(PadButton::Start)) return bikes() ? Result::Ride : Result::Export;
    if (m.pressed(PadButton::Select)) return bikes() ? activate(Paint, 0, window) : Result::Wheels;
    if (m.pressed(PadButton::R2)) return Result::ExportAll;
    if (sheet_ || focus_sheet_) {
        if (m.pressed(PadButton::Cross)) {
            if (bikes()) return Result::Inspect;
            focus_sheet_ = sheet_ = false;
        }
        if (const int v = m.vertical()) body_.jump(body_.offset() + float(v) * 50);
        if (bikes() && focus_sheet_ && m.horizontal() < 0) focus_sheet_ = false;
        if ((sheet_ || bikes()) && shoulder) choose(selected_ + shoulder, true);
        else if (shoulder) turn(shoulder);
        if (const int h = m.horizontal()) turn(h);
        return Result::None;
    }
    const int h = m.horizontal(), v = m.vertical();
    if (v < 0 && selected_ < columns_) toolbar_ = 1;
    else if (jump || shoulder || v) choose(selected_ + (jump ? jump : shoulder ? shoulder * 10 : v * columns_), true);
    else if (columns_ > 1 && h) choose(selected_ + h, true);
    else if (bikes() && h > 0 && split() && body_.limit() > 0) focus_sheet_ = true;
    else if (h) turn(h);
    if (m.pressed(PadButton::Cross)) {
        if (!split()) sheet_ = true;
        else if (bikes()) return Result::Inspect;
        else focus_sheet_ = true;
    }
    return Result::None;
}

void VehicleCatalog::draw_header(Ui& ui) {
    const auto s = ui.safe();
    const bool short_header = s.w < 700;
    const auto& p = ui.palette();
    const float h = ui.header_height();
    struct Button { Hit key; std::string label; float width; };
    std::vector<Button> buttons;
    if (sheet_) {
        buttons.push_back({Prev, "<  Prev", 82});
        buttons.push_back({Next, "Next  >", 82});
    } else if (!records_.empty()) {
        buttons.push_back({Search, query_.empty() ? "Search" : query_, query_.empty() ? 82.0f : 105.0f});
        if (!query_.empty()) buttons.push_back({Clear, "Clear", 59});
        buttons.push_back({Order, {}, 91});
        if (!narrow_) buttons.push_back({Layout, index_ ? "Split" : "Index", 72});
    }
    if (!bikes() && (sheet_ || split()) && !actions.empty() && source()) buttons.push_back({Export, "Export", 78});
    float total = 0;
    for (const auto& b : buttons) total += b.width;
    const float scale = total ? std::min(1.0f, (s.w - 180) / total) : 1;
    float x = s.right() - 6 - total * scale;
    const std::string count = busy || records_.empty() ? "" :
        std::to_string(order_.size()) + (bikes() ? " bike" : " car") + (order_.size() == 1 ? "" : "s");
    std::string title = bikes() ? "Bike database" : "Car database";
    if (x - s.x < 222) title = bikes() ? "Bikes" : "Cars";
    UiRect back;
    menu_header(ui, title, !short_header || x - s.x > 290 ? count : "", &back, sheet_ ? "List" : "Back", x);
    hits_.add(back, Back);
    toolbar_keys_.clear();
    for (const auto& b : buttons) {
        UiRect box{x, s.y, b.width * scale, h};
        toolbar_keys_.push_back(b.key);
        const bool on = toolbar_ == int(toolbar_keys_.size());
        if (b.key == Order) {
            menu_button(ui, box, "", on);
            ui.label({box.x + 3, box.y, box.w - 17, box.h}, sort_name(sort_), 15, p.ink, .5f);
            const float ax = box.right() - 13, cy = box.y + box.h/2;
            const bool up = (sort_ != Sort::Power && sort_ != Sort::Price) != reverse_;
            for (int j = 0; j < 4; ++j) {
                const float k = float(j);
                ui.fill(ax - k, cy + (k-2) * (up ? 1.0f : -1.0f), 1 + k*2, 1.4f, p.bright);
            }
        } else menu_button(ui, box, b.label, on);
        hits_.add(box, b.key);
        x = box.right();
    }
}

void VehicleCatalog::draw_row(Ui& ui, UiRect r, int i) {
    const auto& c = record(i);
    const auto& p = ui.palette();
    const bool selected = i == selected_ && pressed_ < 0, pressed = i == pressed_;
    if (selected || pressed) ui.selection(r, pressed);
    else ui.fill(r.x, r.bottom() - 1, r.w, 1, Color{177,204,248,38});
    const Color dim = selected || pressed ? p.ink : p.muted;
    const std::string year = c.year > 0 ? std::to_string(c.year) : "";
    std::string value = year;
    if (sort_ == Sort::Power) value = c.power > 0 ? std::to_string(c.power) + " " + unit_ : "-";
    if (sort_ == Sort::Weight) value = c.weight > 0 ? std::to_string(c.weight) + " kg" : "-";
    if (sort_ == Sort::Price) value = c.price_text;
    const float end = r.right() - 12;
    const float side = value.empty() ? 0 : std::min(r.w * .35f, Ui::measure(value, 14) + 12);
    ui.label({end - side, r.y, side, r.h}, value, 14, dim, 1);
    const float x = r.x + 13, room = end - side - x;
    const std::string model = model_name(c);
    if (ui.touch() && !c.maker.empty()) {
        ui.label({x, r.y + 3, room, 16}, c.maker + (value == year || year.empty() ? "" : "   " + year), 13, dim);
        ui.label({x, r.y + 18, room, 23}, model, 18, p.ink, 0, FontFace::Title);
    } else {
        const float mw = std::min(room * .35f, Ui::measure(c.maker, 14) + 1);
        const float prefix = c.maker.empty() ? 0 : mw + 7;
        if (mw > 0) ui.label({x, r.y, mw, r.h}, c.maker, 14, dim);
        ui.label({x + prefix, r.y, room - prefix, r.h}, model, 16, p.ink);
    }
    hits_.add(intersect(r, list_.view()), Entry, i);
}

void VehicleCatalog::draw_list(Ui& ui, UiRect r) {
    const int cols = split() || narrow_ ? 1 : 2;
    // Keep the scroll position for each layout. If the player has scrolled
    // past the selection, carry the first visible car into the other layout.
    const bool switching = columns_ != cols;
    const int first = list_.first() * columns_;
    const bool browsing = !follow_ && list_.view().h > 0 && (selected_ < first || selected_ >= list_.end() * columns_);
    if (switching) {
        list_.stop();
        std::swap(list_, other_list_);
        columns_ = cols;
    }
    const float pitch = ui.row_height(), w = std::floor((r.w - 5) / float(cols));
    const int n = int(order_.size());
    const bool resized = list_.view().h != r.h || list_.row(0).h != pitch;
    list_.layout(r, float((n + cols - 1) / cols) * pitch, pitch);
    if (switching && browsing) list_.jump(float(first / cols) * pitch);
    else if (follow_ || (!browsing && (switching || resized))) list_.show_row(selected_ / cols);
    follow_ = false;
    ui.fill(0, r.y, r.right(), r.h, ui.palette().dark);
    MenuClip clip(ui, r);
    for (int i = list_.first() * cols; i < std::min(n, list_.end() * cols); ++i) {
        UiRect row = list_.row(i / cols);
        row.x += w * float(i % cols);
        row.w = w;
        draw_row(ui, row, i);
    }
    if (cols == 2) ui.fill(r.x + w - 1, r.y, 1, r.h, ui.palette().panel);
    list_.draw(ui);
}

namespace {

void draw_curve(Ui& ui, UiRect r, const CatalogCurve& curve, overlay::Host* overlays) {
    const auto& p = ui.palette();
    const size_t n = std::min({curve.rpm.size(), curve.power.size(), curve.torque.size()});
    if (n < 2 || r.w <= 0 || r.h <= 8) return;
    const float start = curve.rpm.front(), end = std::max(curve.rpm[n - 1], curve.limit);
    auto px = [&](float rpm) { return r.x + r.w * (rpm - start) / std::max(1.f, end - start); };
    ui.fill(r.x, r.y, r.w, r.h, p.light);
    const int spacing = (end - start) / 1000 * 26 > r.w ? 2000 : 1000;
    for (int k = int(std::ceil(start / float(spacing))) * spacing; float(k) <= end; k += spacing) {
        const float x = px(float(k));
        ui.fill(x, r.y, 1, r.h, p.line);
        ui.label({x - 16, r.bottom(), 32, 17}, std::to_string(k / 1000), 13, p.faint, .5f);
    }
    // Label the measured peaks on both scales. Leave headroom inside the
    // plot without presenting the padding as extra power or torque.
    const float span = r.h - 8;
    for (int i = 1; i <= 4; ++i) ui.fill(r.x, r.bottom() - span * float(i) / 4, r.w, 1, p.line);
    ui.label({r.x, r.bottom() + 16, r.w, 16}, "x 1,000 rpm", 13, p.faint, 1);
    const bool annotate = overlays && overlays->active(overlay::Hook::EngineCurve) && end > start;
    std::vector<overlay::Graph::Point> points[2];
    auto plot = [&](const std::vector<float>& values, const std::string& unit, Color c, bool right) {
        const float peak = *std::max_element(values.begin(), values.begin() + n);
        if (peak <= 0) return;
        std::vector<SDL_FPoint> pts;
        for (size_t i = 0; i < n; ++i)
            pts.push_back({px(curve.rpm[i]), r.bottom() - span * std::clamp(values[i] / peak, 0.0f, 1.0f)});
        if (annotate) {
            auto& line = points[right];
            line.reserve(n);
            for (const auto& pt : pts) line.push_back({(pt.x - r.x) / r.w, (r.bottom() - pt.y) / r.h});
        }
        SDL_SetRenderDrawColor(ui.renderer(), c.r, c.g, c.b, 255);
        for (int i = 0; i < 3; ++i) {
            SDL_RenderLines(ui.renderer(), pts.data(), int(n));
            for (auto& pt : pts) pt.y += 0.65f;
        }
        const float x = right ? r.right() + 3 : r.x - 46;
        char tick[32];
        SDL_snprintf(tick, sizeof tick, ui.title() == MenuTitle::GT4 && peak < 1000 ? "%.1f" : "%.0f", double(peak));
        ui.label({x,r.y,43,16}, tick, 14, c, right ? 0.f : 1.f);
        ui.label({x,r.y+16,43,16}, unit, 14, c, right ? 0.f : 1.f);
        ui.label({x,r.bottom()-14,43,16}, "0", 13, p.faint, right ? 0.f : 1.f);
    };
    const Color torque = ui.title() == MenuTitle::GT3 ? Color{128,191,255} :
                         ui.title() == MenuTitle::TT ? p.text : Color{177,37,54};
    plot(curve.torque, curve.torque_unit, torque, true);
    plot(curve.power, curve.power_unit, p.key, false);
    // Draw both annotations over the finished chart. The viewport also clips a
    // partially scrolled bike sheet, so an extension cannot cover the list or tabs.
    if (annotate) {
        MenuClip clip(ui, r);
        auto draw = [&](bool right, Color c) {
            if (points[right].empty()) return;
            const u32 rgba = (u32(c.r) << 24) | (u32(c.g) << 16) | (u32(c.b) << 8) | c.a;
            const overlay::Graph graph{points[right], r.w, r.h, int(start), int(end), !right, rgba};
            overlay::render(ui, overlays->draw(graph), {r.x, r.y});
        };
        draw(true, torque);
        draw(false, p.key);
    }
}

} // namespace

// Break at a section boundary when both columns can fit names and units.
void VehicleSheet::layout(float width, bool specs) const {
    if (width_ == width && specs_ == specs) return;
    width_ = width;
    specs_ = specs;
    size_t split = lines_.size();
    if (specs && width >= 428) {
        for (size_t i = 1; i < lines_.size(); ++i)
            if (lines_[i].kind == Kind::Heading && std::abs(int(2*i)-int(lines_.size())) < std::abs(int(2*split)-int(lines_.size())))
                split = i;
    }
    const bool two = split < lines_.size();
    const float w = two ? std::floor((width - 42) / 2) : width - 30;
    em_ = two ? 14.0f : 15.0f;
    height_ = 0;
    float x = 14, y = 0;
    placed_.clear();
    placed_.reserve(lines_.size());
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (i == split) x += w + 14, y = 0;
        const auto& line = lines_[i];
        const float indent = line.kind == Kind::Rule ? 12.0f : 0.0f;
        Placed r{x + indent, y, 25, w - indent, 0, {}, {}};
        if (line.kind != Kind::Heading) {
            if (!line.value.empty()) {
                const float need = Ui::measure(line.value, em_) + 2;
                // Right align all values, letting a long figure borrow space from a short label.
                const float min_label = std::min(w * .4f, Ui::measure(line.label, em_) + 2);
                r.value_width = specs ? std::clamp(need, w * .56f, std::max(w * .56f, w - min_label - 6))
                                      : std::min(w * .42f, need);
                r.label_width -= r.value_width + 6;
                r.value = Ui::wrap(line.value, r.value_width * Ui::kBodyEm / em_);
            }
            r.label = Ui::wrap(line.label, r.label_width * Ui::kBodyEm / em_);
            r.height = float(std::max<size_t>({1, r.label.size(), r.value.size()})) * 18 + 3;
        }
        y += r.height;
        height_ = std::max(height_, y);
        placed_.push_back(std::move(r));
    }
}

void VehicleSheet::draw_facts(Ui& ui, UiRect view, MenuScroll& scroll, bool specs, overlay::Host* overlays) const {
    const auto& p = ui.palette();
    layout(view.w, specs);
    // A dedicated Power tab leads with the plot. On a combined spec sheet
    // keep the facts at the top and let the chart use the space below.
    const float graph_top = specs ? height_ + 16 : 8;
    const float room = view.h - graph_top - 40;
    // Fit the entire chart when there's enough room to read it. Otherwise
    // give it its own scrollable area, capped at one viewport.
    const float minimum = std::clamp(view.h - 48, 60.0f, 112.0f);
    const float graph = !curve ? 0 : room >= 76 ? std::min(room, 215.0f) : minimum;
    const float start = curve && !specs ? graph + 44 : 7;
    const float content = curve && specs ? graph_top + graph + 40 : start + height_ + 10;
    scroll.layout(view, content, 35);
    MenuClip clip(ui, view);
    const UiRect plot{view.x + 48, view.y + graph_top - scroll.offset(), view.w - 96, graph};
    if (curve) {
        const bool visible = plot.y < view.bottom() && plot.bottom() > view.y;
        draw_curve(ui, plot, *curve, visible ? overlays : nullptr);
    }
    const float y = view.y + start - scroll.offset();
    // Long single-column pages are in display order, so skip straight to the first visible row.
    size_t first = 0;
    if (!specs)
        first = size_t(std::lower_bound(placed_.begin(), placed_.end(), view.y - y,
            [](const Placed& r, float offset) { return r.y + r.height < offset; }) - placed_.begin());
    for (size_t i = first; i < placed_.size(); ++i) {
        const auto& r = placed_[i];
        const float x = view.x + r.x, top = y + r.y;
        if (!specs && top >= view.bottom()) break;
        if (top >= view.bottom() || top + r.height <= view.y) continue;
        const auto& line = lines_[i];
        if (line.kind == Kind::Heading) {
            ui.label({x, top, r.label_width, 23}, line.label, 16, p.key, 0, FontFace::Title);
            ui.fill(x, top + 22, r.label_width, 1, p.line);
            continue;
        }
        const Color color = line.kind == Kind::Bad ? p.danger : line.kind == Kind::Good ?
                            (ui.title() == MenuTitle::GT3 ? Color{113,225,156} : Color{22,112,66}) : p.text;
        if (line.kind == Kind::Rule) ui.fill(x - 9, top + 3, 2, r.height - 6, p.line);
        const Color label = line.kind == Kind::Rule || (specs && !r.value.empty()) ? p.faint : p.text;
        for (size_t j = 0; j < r.label.size(); ++j)
            ui.label({x, top + float(j)*18, r.label_width, 19}, r.label[j], em_, label);
        for (size_t j = 0; j < r.value.size(); ++j)
            ui.label({x + r.label_width + 6, top + float(j)*18, r.value_width, 19}, r.value[j], em_, color, 1);
    }
    scroll.draw(ui, true);
}

void VehicleCatalog::draw_sheet(Ui& ui, UiRect r, const VehicleSheet& sheet, overlay::Host* overlays) {
    const auto& p = ui.palette();
    ui.fill(r.x, r.y, ui.width() - r.x, r.h, p.paper);
    const bool compact = r.h < (bikes() ? 390 : 350);
    const float summary = compact ? 61.0f : 76.0f, metrics = compact ? 36.0f : 44.0f;
    const float tag = sheet.price.empty() ? 0 : std::min(r.w * .36f, Ui::measure(sheet.price, 17) + 10);
    const float width = r.w - 28;
    const std::string title = sheet.name.empty() ? model_name(record(selected_)) : sheet.name;
    ui.label({r.x + 14, r.y + 4, width - tag, 21}, sheet.origin, 15, p.faint);
    ui.label({r.right() - 14 - tag, r.y + 4, tag, 22}, sheet.price, 17, p.key, 1, FontFace::Title);
    float em = compact ? 26.0f : 32.0f;
    if (const float need = Ui::measure(title, em, FontFace::Title); need > width) em = std::max(18.f, em * width / need);
    const float name_y = r.y + (sheet.origin.empty() && !tag ? 0 : 22);
    ui.label({r.x + 14, name_y, width, r.y + summary - name_y - 2}, title, em, p.text, 0, FontFace::Title);
    float y = r.y + summary;
    ui.fill(r.x, y, r.w, metrics, p.dark);
    const float mw = r.w / float(std::max<size_t>(1, sheet.measures.size()));
    for (size_t i = 0; i < sheet.measures.size(); ++i) {
        const float x = r.x + float(i) * mw;
        if (i) ui.fill(x, y + 8, 1, metrics - 16, Color{195,208,242,76});
        const auto& value = sheet.measures[i];
        const bool rated = !i && tab_ == Tab::Power && value != "-";
        ui.label({x + 3, y, mw - 6, metrics}, rated ? "Rated " + value : value, compact ? 20.f : 23.f, p.ink, .5f, FontFace::Title);
    }
    y += metrics;
    float bottom = r.bottom();
    if (tabs()) {
        constexpr const char* names[]{"Specs", "Power", "Parts", "Events"};
        const float th = ui.touch() ? 44.0f : 34.0f, tw = r.w / float(tabs());
        for (int i = 0; i < tabs(); ++i) {
            const UiRect box{r.x + float(i)*tw, y, tw, th};
            const bool on = i == int(tab_);
            ui.fill(box.x, y, tw, th, on ? p.paper : p.light);
            ui.fill(box.x, y + th - (on ? 3 : 1), tw, on ? 3 : 1, on ? p.key : p.line);
            ui.label(box, names[i], 16, on ? p.key : p.faint, .5f);
            hits_.add(box, Section, i);
        }
        y += th;
    } else {
        const float h = ui.touch() ? 46.0f : 38.0f;
        bottom -= h;
        ui.fill(r.x, bottom, r.w, h, p.light);
        const float w = r.w / (can_paint() ? 3 : 2);
        auto button = [&](int i, Hit key, const char* label) {
            const UiRect box{r.x + w*float(i), bottom, w, h};
            menu_button(ui, box, label, false, key == Ride);
            hits_.add(box, key);
        };
        int slot = 0;
        if (can_paint()) button(slot++, Paint, "Finish");
        button(slot++, Inspect, "Inspect");
        button(slot, Ride, "Quick race");
    }
    const UiRect view{r.x, y, r.w, std::max(1.f, bottom-y)};
    sheet.draw_facts(ui, view, body_, tab_ == Tab::Specs, overlays);
    if (focus_sheet_) ui.frame(view.x, view.y, view.w, view.h, p.key);
}

void VehicleCatalog::draw(Ui& ui, const VehicleSheet& details, overlay::Host* overlays) {
    const auto s = ui.safe();
    if (narrow_ != (s.w < 600)) {
        narrow_ = s.w < 600;
        if (split() && sheet_) {
            sheet_ = false;
            focus_sheet_ = !ui.touch();
        } else if (narrow_ && focus_sheet_) {
            sheet_ = true;
            focus_sheet_ = false;
        }
        follow_ = true;
    }
    hits_.clear();
    draw_header(ui);
    UiRect r = menu_body(ui);
    if (!status.empty()) {
        menu_note(ui, {r.x, r.y, r.w, 25}, status);
        r.y += 25;
        r.h -= 25;
    }
    if (order_.empty()) {
        std::string message = busy ? "Reading the database..." : !error.empty() ? error :
            !query_.empty() ? "No results for “" + query_ + "”" : bikes() ? "No bikes on this disc." : "No cars on this disc.";
        ui.label(inset(r, 12), message, 19, ui.palette().ink, .5f);
        if (!query_.empty()) {
            UiRect clear{r.x + (r.w-144)/2, r.y + r.h/2 + 20, 144, 46};
            menu_button(ui, clear, "Clear search", true);
            hits_.add(clear, Clear);
        }
    } else {
        const float w = split() ? std::round(r.w * .40f) : sheet_ ? 0 : r.w;
        if (w > 0) draw_list(ui, {r.x, r.y, w, r.h});
        if (w < r.w) draw_sheet(ui, {r.x + w, r.y, r.w - w, r.h}, details, overlays);
    }
    std::string hints = "{Up/Down}  Select     {L1}/{R1}  Jump 10     {Left/Right}  Tab     {Cross}  Details";
    if (!split() && !sheet_) hints = "{Arrows}  Select     {L1}/{R1}  Jump 10     {Cross}  Details";
    else if (bikes()) {
        hints = sheet_ || focus_sheet_ ? "{L1}/{R1}  Bike" : "{Up/Down}  Bike";
        if (body_.limit() > 0) hints += sheet_ || focus_sheet_ ? "     {Up/Down}  Scroll" : "     {Right}  Details";
        hints += "     {Cross}  Inspect";
        if (can_paint()) hints += "     {Select}  Finish";
        hints += "     {Start}  Quick race";
    } else if (sheet_ || focus_sheet_) hints = "{Up/Down}  Scroll     {Left/Right}  Tab";
    if (order_.empty()) hints.clear();
    if (!records_.empty()) hints += "     {Square|S}  Sort     {L2|F}  Search";
    menu_footer(ui, hints + "     {Triangle}  Back");
    options_.draw(ui);
    keyboard_.draw(ui, edit_);
}

} // namespace gt3r
