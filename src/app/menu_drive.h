#pragma once

#include "app/menu_search.h"
#include "app/menu_tools.h"

#include <optional>

namespace gt3r {

// GT3's Time trial and GT4's Drive start with a course and a car. A tap
// only selects a row. The pinned Drive button uses the underlying game IDs,
// including after a search or a return from a replay.
class DriveLists {
public:
    struct Item { std::string name, key; };
    std::vector<Item> courses, cars;
    enum class Result { None, Back, Drive, Replays, Gearbox };

    void open(int course, int car) {
        course_.reset(course);
        car_.query.clear();
        filter(car);
    }
    void cancel() { course_.cancel(); car_.list.cancel(); }
    bool clickable(float x, float y) const {
        if (search_.active()) return search_.clickable(x, y);
        return tools_.at(x, y) || course_.at(x, y) >= 0 || car_.list.at(x, y) >= 0;
    }
    void event(const SDL_Event& e) { search_.event(e); }

    Result update(SDL_Window* window, const MenuInput& m, const std::vector<MenuAction>& actions, double dt,
                  int& course, int& car, bool trial) {
        if (search_.active()) {
            if (search_.update(m, actions, car_.query)) filter(car);
            return Result::None;
        }
        const int tool = tools_.clicked(actions, Back);
        if (tool == Back || m.pressed(PadButton::Triangle) || (!trial && m.pressed(PadButton::Circle))) return Result::Back;
        if (trial && (tool == Replays || m.pressed(PadButton::Circle))) return Result::Replays;
        if (tool == Search || search_.requested(m)) {
            column_ = 1;
            cancel();
            search_.open(window, "Find a car", car_.query);
            return Result::None;
        }
        if (tool == Clear || m.pressed(PadButton::R2)) {
            car_.query.clear();
            filter(car);
            return Result::None;
        }
        column_ = std::clamp(column_ + m.horizontal(), 0, 1);
        for (const auto& a : actions) {
            if (a.kind != MenuAction::Kind::Click) continue;
            if (course_.at(a.x, a.y) >= 0) column_ = 0;
            if (car_.list.at(a.x, a.y) >= 0) column_ = 1;
        }
        const MenuInput idle;
        course_.update(column_ == 0 ? m : idle, actions, dt, int(courses.size()), 12);
        car_.list.update(column_ == 1 ? m : idle, actions, dt, car_.size(), 12);
        course = course_.selected;
        if (car_.size()) car = car_.current();
        if (trial && (tool == Gearbox || m.pressed(PadButton::Square))) return Result::Gearbox;
        if (can_drive() && (tool == Drive || m.pressed(PadButton::Cross) || m.pressed(PadButton::Start))) {
            cancel();
            return Result::Drive;
        }
        return Result::None;
    }

    void draw(Ui& ui, const std::string& error, std::optional<bool> automatic = {}) {
        const bool filtered = !car_.query.empty();
        const MenuTools::Button search{filtered ? Clear : Search, filtered ? "Clear" : "Find car"};
        const MenuTools::Button drive{can_drive() ? Drive : 0, "Drive", can_drive(), 88};
        if (automatic)
            tools_.header(ui, "Time trial", "", Back, {{Replays, "Replays"}, {Gearbox, *automatic ? "Automatic" : "Manual", false, 104},
                                                       search, drive});
        else tools_.header(ui, "Drive", "", Back, {search, drive});
        UiRect body = menu_body(ui);
        if (!error.empty()) body = menu_message(ui, body, error, true);
        const float w = std::floor(body.w * 0.39f);
        pane(ui, {body.x, body.y, w, body.h}, "Course", false);
        pane(ui, {body.x + w + 4, body.y, body.w - w - 4, body.h}, filtered ? "Cars   /   " + car_.query : "Car", true);
        if (automatic)
            menu_footer(ui, "{Left/Right} List   {L2} Find car   {Square} Gearbox   {Circle} Replays   {Cross} Drive   {Triangle} Back");
        else menu_footer(ui, "{Left/Right} List   {L1}/{R1} Page   {L2} Find car   {Cross} Drive   {Triangle} Back");
        search_.draw(ui);
    }

private:
    enum { Back = 1, Drive, Replays, Gearbox, Search, Clear };
    int column_ = 0;
    MenuList course_;
    MenuIndex car_;
    MenuTools tools_;
    MenuSearch search_;

    bool can_drive() const { return !courses.empty() && car_.size() > 0; }
    void filter(int car) {
        car_.filter(int(cars.size()), car, [&](int i) {
            const auto& c = cars[size_t(i)];
            return c.name + c.key;
        });
    }
    void pane(Ui& ui, UiRect r, std::string_view title, bool car) {
        auto& list = car ? car_.list : course_;
        const int count = car ? car_.size() : int(courses.size());
        const bool focus = column_ == int(car);
        const auto& p = ui.palette();
        const UiRect bar{r.x, r.y, r.w, 31};
        ui.fill(bar.x, bar.y, bar.w, bar.h, focus ? p.chrome : p.panel);
        ui.label({bar.x + 12, bar.y, bar.w - 65, bar.h}, title, 16, focus ? p.bright : p.ink, 0, FontFace::Title);
        ui.label(inset(bar, 12), std::to_string(count), 15, p.muted, 1);
        r.y += bar.h, r.h -= bar.h;
        // Fit whole rows when opening on the previous run's selection.
        const float rows = std::max(1.0f, std::floor(r.h / (ui.touch() ? 44.0f : 27.0f)));
        list.draw(ui, r, count, [&](int i, UiRect box, bool selected, bool held) {
            const auto& entry = car ? cars[size_t(car_.row(i))] : courses[size_t(i)];
            if (selected && !focus) ui.fill(box.x, box.y, box.w, box.h, p.light);
            menu_row(ui, box, entry.name, selected && !focus ? "Selected" : "", selected && focus, true, true, held);
        }, true, r.h / rows);
        if (!count) menu_note(ui, r, car && !car_.query.empty() ? "No matching cars" : "No entries");
    }
};

} // namespace gt3r
