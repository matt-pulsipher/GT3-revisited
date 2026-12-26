#include "app/course_pages.h"

#include "app/menu_widgets.h"

#include <cmath>
#include <cstdio>

namespace gt3r {

void CoursePages::open(CourseSide& side, const std::vector<PickerCourse>& courses, int selected,
                       std::function<u32(const std::string&)> length_m) {
    side_ = &side;
    courses_ = &courses;
    length_m_ = std::move(length_m);
    sel_ = std::clamp(selected, 0, std::max(0, int(courses.size()) - 1));
    pointer_.clear();
    hits_.clear();
    search_.close();
    filter({});
}

void CoursePages::filter(std::string query) {
    index_.query = std::move(query);
    index_.filter(int(courses_->size()), sel_, [&](int i) {
        const auto& c = (*courses_)[size_t(i)];
        return c.name + c.label;
    });
    if (index_.size()) sel_ = index_.current();
}

bool CoursePages::clickable(float x, float y) const {
    if (search_.active()) return search_.clickable(x, y);
    return hits_.at(x, y) || (index_.size() && index_.list.at(x, y) >= 0);
}

CoursePages::Result CoursePages::update() {
    const auto& m = side_->menu();
    const auto actions = pointer_.take();
    if (search_.active()) {
        std::string query;
        if (search_.update(m, actions, query)) filter(std::move(query));
        return Result::None;
    }
    bool back = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
    bool choose = m.pressed(PadButton::Cross);
    bool find = search_.requested(m), clear = !index_.query.empty() && m.pressed(PadButton::R2);
    for (const auto& a : actions) {
        if (a.kind == MenuAction::Kind::Back) back = true;
        if (a.kind == MenuAction::Kind::Click) {
            if (const auto* h = hits_.at(a.x, a.y)) {
                back |= h->id == kBack;
                choose |= h->id == kChoose;
                find |= h->id == kSearch;
                clear |= h->id == kClear;
            }
        }
    }
    if (back) {
        side_->sound("cancel");
        return Result::Cancelled;
    }
    if (find || clear) {
        if (find) search_.open(SDL_GetRenderWindow(side_->renderer()), "Find a course", index_.query);
        else filter({});
        return Result::None;
    }
    const int n = index_.size();
    auto& list = index_.list;
    if (!n) return Result::None;
    if (int d = m.horizontal()) list.focus(std::clamp(list.selected + d, 0, n - 1));
    const int hit = list.update(m, actions, m.dt(), n);
    const int now = index_.current();
    if (choose || (hit >= 0 && now == sel_)) {
        sel_ = now;
        side_->sound("ok");
        return Result::Chosen;
    }
    if (now != sel_) sel_ = now, side_->sound("cursor");
    return Result::None;
}

void CoursePages::render(Ui& ui) {
    hits_.clear();
    ui.clear();
    const auto& p = ui.palette();
    const bool pad = ui.menu_device() == MenuDevice::Controller;
    const UiRect safe = ui.safe(), body = menu_body(ui);
    const UiRect list{body.x, body.y, std::floor(body.w * (ui.touch() ? 0.418f : 0.402f)), body.h};
    const int count = index_.size();
    const auto& query = index_.query;
    float title_end;
    if (pad) {
        title_end = menu_path(ui, origin_, "Course", query);
    } else {
        const UiRect choose{safe.right() - 112, safe.y, 112, ui.header_height()};
        const UiRect find{(count ? choose.x : safe.right()) - 82, safe.y, 82, choose.h};
        UiRect back;
        menu_header(ui, "Course", {}, &back);
        title_end = back.right() + 15 + Ui::measure("Course", 21, FontFace::Title);
        hits_.add(back, kBack);
        ui.label({list.right() + 8, safe.y, find.x - list.right() - 18, choose.h}, query, 15, p.muted, 1);
        menu_button(ui, find, query.empty() ? "Find" : "Clear", hovering(pointer_, find));
        hits_.add(find, query.empty() ? kSearch : kClear);
        if (count) {
            menu_button(ui, choose, "Use course", hovering(pointer_, choose), ui.touch());
            hits_.add(choose, kChoose);
        }
    }
    if (count) {
        const std::string pos = std::to_string(index_.list.selected + 1) + " / " + std::to_string(count);
        if (title_end + 26 + Ui::measure(pos, 15) <= list.right())
            ui.label({list.right() - 76, safe.y, 62, ui.header_height()}, pos, 15, p.muted, 1);
        index_.list.draw(ui, list, count, [&](int i, UiRect r, bool active, bool held) {
            const auto& c = (*courses_)[size_t(index_.row(i))];
            menu_row(ui, r, c.name, {}, active, false, true, held);
        }, false, picker_pitch(ui, list.h));
        draw_course(ui, {list.right() + 4, body.y, body.right() - list.right() - 4, body.h});
    } else {
        menu_note(ui, {body.x, body.y, body.w, ui.row_height()}, query.empty() ? "No courses" : "No matches for " + query);
    }
    std::string hint;
    if (count) hint = "{Up/Down} Browse    ";
    if (count > 10) hint += "{L1}/{R1} Jump 10    ";
    hint += "{L2|F} Find    ";
    if (!query.empty()) hint += "{R2} Clear    ";
    if (count) hint += "{Cross} Use course    ";
    menu_footer(ui, hint + "{Triangle} Back");
    search_.draw(ui);
}

void CoursePages::draw_course(Ui& ui, UiRect sheet) {
    const auto& p = ui.palette();
    MenuClip clip(ui, sheet);
    const auto& c = (*courses_)[size_t(sel_)];
    const bool diagram = side_->course_has_diagram(c.label);
    const float h = diagram ? std::floor(sheet.h * (ui.touch() ? 0.5f : 0.53f)) : sheet.h - 54;
    ui.gradient(sheet, p.panel, p.deep, true);
    const bool photo = side_->course_still(c.label, {sheet.x, sheet.y, sheet.w, h}, true);
    const float top = sheet.y + (photo ? h : 50);
    if (photo) {
        ui.gradient({sheet.x, sheet.y + h * 0.42f, sheet.w, h * 0.58f}, {4, 9, 17, 0}, {3, 9, 22, 234}, true);
    }
    const float em = ui.touch() ? 23.0f : 26.0f;
    const float width = sheet.w - 32;
    const float fit = em * width / std::max(1.0f, Ui::measure(c.name, em, FontFace::Title));
    const float size = std::clamp(fit, 17.0f, em);
    // Keep distinguishing suffixes visible for a long name on a small phone.
    if (fit < 17 && photo) {
        const auto lines = Ui::wrap(c.name, width * Ui::kBodyEm / 17);
        const float y = top - 10 - float(lines.size()) * 20;
        for (size_t i = 0; i < lines.size(); ++i)
            ui.label({sheet.x + 16, y + float(i) * 20, width, 20}, lines[i], 17, p.ink, 0, FontFace::Title);
    } else {
        ui.label({sheet.x + 16, top - (photo ? 45 : 50), width, photo ? 35.0f : 50.0f}, c.name, size, p.ink, 0, FontFace::Title);
    }
    ui.fill(sheet.x, top, sheet.w, 1, p.line);
    const u32 length = length_m_ ? length_m_(c.label) : 0;
    const bool reverse = c.label.starts_with("r_") && c.name.find("Reverse") == std::string::npos;
    if (!diagram) {
        std::string facts;
        if (length) {
            char buf[64];
            std::snprintf(buf, sizeof buf, "%.3f km    %.3f mi", double(length) / 1000.0, double(length) / 1609.344);
            facts = buf;
        }
        if (reverse) facts += "    Reverse";
        const std::string grid = c.grid ? "Grid limit   " + std::to_string(c.grid) : "";
        const float w = Ui::measure(grid, 15);
        ui.label({sheet.x + 14, top, sheet.w - w - 34, 54}, facts, 17, p.ink);
        ui.label({sheet.right() - w - 14, top, w, 54}, grid, 15, p.muted, 1);
        return;
    }
    const float split = sheet.x + sheet.w * 0.64f;
    const float height = sheet.bottom() - top;
    const SDL_FRect map{sheet.x + 14, top + 14, split - sheet.x - 28, height - 28};
    const bool has_map = side_->course_map(c.label, map);
    const float info = (length ? 48.0f : 0.0f) + (reverse ? 20.0f : 0.0f) + (c.grid ? 20.0f : 0.0f);
    const float x = split + 10, w = sheet.right() - x - 10;
    const float logo_h = std::min(height * 0.45f, height - info - 12);
    const bool logo = has_map ? (logo_h > 16 && side_->course_logo(c.label, {x, top + 8, w, logo_h}))
                              : side_->course_logo(c.label, map);
    if (has_map && (info || logo)) ui.fill(split, top + 12, 1, height - 24, p.line);
    float y = top + (height - info + (has_map && logo ? logo_h : 0)) * 0.5f;
    if (length) {
        char buf[40];
        std::snprintf(buf, sizeof buf, "%.3f km", double(length) / 1000.0);
        ui.label({x, y, w, 26}, buf, w < 90 ? 18 : 22, p.ink, 0.5f, FontFace::Title);
        std::snprintf(buf, sizeof buf, "%.3f mi", double(length) / 1609.344);
        ui.label({x, y + 26, w, 20}, buf, 15, p.muted, 0.5f);
        y += 48;
    }
    if (reverse) {
        ui.label({x, y, w, 20}, "Reverse", 15, p.bright, 0.5f);
        y += 20;
    }
    if (c.grid) ui.label({x, y, w, 20}, "Grid limit   " + std::to_string(c.grid), 15, p.muted, 0.5f);
}

} // namespace gt3r
