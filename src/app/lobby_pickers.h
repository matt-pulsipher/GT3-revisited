#pragma once

// The car page and the course page without a game (docs/dev/ONLINE.md "Pickers"): the online lobby's, and every other page's
// that lets the player choose a car or a course.
//
//   Car: a maker page (the makers' logos, with flags by region where the game has them; the garage first) or a class page (a
//   game with classes: their logos, then the garage), then the group's cars: the strip of the cars' icons, the car, the paint
//   column with each paint's color and name, and its facts. With an `allowed` test (the lobby's rules) the pages list only
//   the cars allowed (no switch to show cars that do not satisfy the limit). Opened on a car, the car page's back leaves the picker; a car page reached from the maker or class page
//   goes back there. Either way a button above the colors goes to that page (Up from the first color, or Circle).
//   Course: the course's still behind, its logo and map, the strip of the courses' icons.
//
// What has no picture is drawn as text. The pictures, paints, facts and sounds are the game's (PickerSide). Built by every game
// on this engine, so it includes nothing of a game or of the app's App.
//
// Pointer input (mouse, touch, the VR pointer; the owner forwards Screen::on_event to event()): the maker / class tiles focus
// under a hovering pointer and open on a click; a click on a strip icon moves the cursor there and a second chooses; the wheel
// and drags move along the strip; the paint chips, the strip's arrows, the tabs and the footer's actions are buttons; the right
// button goes back.

#include "app/menu_widgets.h"
#include "app/online_lobby.h"
#include "app/ui.h"

#include <SDL3/SDL_render.h>

#include <functional>
#include <string>
#include <utility>
#include <vector>

namespace gt3r {

struct PickerCar {
    std::string label, name, model;
    int garage = -1; // the garage's index (the car with its parts and settings)
    bool mod = false;
    std::string maker; // database maker ("NISSAN"); garage cars are listed under the garage
    int paint = 0;     // garage cars: their own paint
    std::string wheel; // garage cars: the fitted wheel ("" = stock)
    // Arcade class cars: the arcade car (table 35 label; `label` is its base car), listed
    // only on the class page.
    std::string arcade;
    int arcade_class = 0;   // the class page it is on, 1.. (PickerSide::classes); 0 = none
    std::string class_text; // its class on the car page ("Class A, 4.6 kg/PS"); "" = none shown
};

// A car's id on a list, in config files and in a race request: an arcade car's label, else its car's.
inline const std::string& car_key(const PickerCar& c) { return c.arcade.empty() ? c.label : c.arcade; }

using PickerCourse = LobbyCourse;

struct PaintInfo {
    u32 rgb = 0; // bytes R, G, B
    std::string name;
};

// "ASTON MARTIN", "aston_martin" -> "astonmartin".
std::string maker_key(const std::string& s);

// What a game gives the pages. Rectangles in UI units; a picture is fitted (aspect kept) and centered, false when there is none.
class PickerSide {
public:
    virtual ~PickerSide() = default;
    virtual SDL_Renderer* renderer() = 0;
    virtual const MenuInput& menu() = 0;
    virtual void sound(const char* name) = 0; // "cursor", "ok", "cancel", "disable"

    // The paints of a car: its own for a garage car, else its list. At least one.
    virtual std::vector<PaintInfo> paints(const PickerCar& c) = 0;
    virtual bool car_icon(const PickerCar& c, const SDL_FRect& dst, float alpha = 1, float bright = 1) = 0;
    // The car itself on the car page.
    virtual bool draw_car(const SDL_FRect& dst, const PickerCar& c, int paint) = 0;
    // The car page's facts in order, label and value (an empty value is not shown).
    virtual std::vector<std::pair<std::string, std::string>> specs(const PickerCar& c) = 0;

    // A maker as its tile names it (default: "ASTON MARTIN" -> "Aston Martin"), its logo, its region (the tiles' order; -1:
    // none, last) and the region's flag. `garage_of`: whose garage ("GT Mode").
    virtual std::string maker_title(const std::string& maker);
    virtual bool maker_logo(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    virtual int maker_region(const std::string&) { return -1; }
    virtual bool region_flag(int, const SDL_FRect&, float alpha = 1) { return false; }
    // The maker's real country flag, small at the tile's top-left (Johan's addition).
    virtual bool maker_flag(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    // The car page's informations panel (Spec II look), drawn into `dst`; false: specs() lines.
    virtual bool draw_info(Ui&, const PickerCar&, const SDL_FRect&) { return false; }
    virtual std::string garage_of() const { return "GT Mode"; }
    // The class page's classes 1 .. classes() (none: no class page), 0 the garage.
    virtual int classes() const { return 0; }
    virtual std::string class_name(int) const { return ""; }
    virtual bool class_logo(int, const SDL_FRect&, float alpha = 1) { return false; }

    virtual bool course_icon(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    virtual bool course_map(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    virtual bool course_logo(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    // The course's picture filling `dst`, cropped to its aspect when `cover`.
    virtual bool course_still(const std::string&, const SDL_FRect&, bool cover, float alpha = 1) { return false; }

    // The player's favorite cars (a lobby's "Favorites only" rule; a garage car is none). `can_change_favorites`: the car
    // page's Square (or its button) adds the car or takes it away; else a favorite is only marked.
    virtual bool favorite(const PickerCar&) { return false; }
    virtual bool can_change_favorites() const { return false; }
    virtual void set_favorite(const PickerCar&, bool) {}
};

class CarPages {
public:
    enum class Result { None, Chosen, Cancelled };
    // `side` and `cars` must outlive the pages while they are open. `note(i, paint)` gives a warning for a car (the lobby's
    // rules), "" when fine. `allowed(i)` (optional): whether the car may be chosen; only those are listed.
    void open(PickerSide& side, const std::vector<PickerCar>& cars, int selected, int paint,
              std::function<std::string(int, int)> note, std::function<bool(int)> allowed = {});
    Result update();
    void render(Ui& ui);
    void event(const SDL_Event& e) { pointer_.event(e); }
    bool clickable(float x, float y) const { return hits_.at(x, y) != nullptr; } // Screen::clickable
    // The cars allowed changed (the lobby's rules or course): lists them again.
    void refresh() {
        if (cars_) regroup();
    }
    void show_groups() { in_group_ = false; } // the maker / class page instead of the car's own
    int car() const { return car_; }
    int paint() const { return paint_; }
    // The class page instead of the maker page; only the allowed cars. Kept between opens.
    bool by_class() const { return by_class_; }
    void set_by_class(bool on) { by_class_ = on; }
    bool in_group() const { return in_group_; }
    // Old sections tabs over the makers grid (Makers/Garage/Find a car/...): labels in
    // order, the first is this page; choosing another calls on_section(index).
    void set_sections(std::vector<std::string> labels, std::function<void(int)> on_section) {
        section_labels_ = std::move(labels), on_section_ = std::move(on_section);
    }

private:
    struct Group {
        std::string maker, title; // maker "" = the garage (or a class)
        std::vector<int> cars;    // indices into cars_
        int region = -1;          // PickerSide::maker_region
        int cls = -1;             // class page: 1.., 0 = the garage; -1 on the maker page
    };
    enum Hit { kTile, kTab, kStrip, kStripArrow, kPaint, kGroupsButton, kFavoriteButton, kFooter, kSection };
    enum Footer { kChoose, kBack, kSwitchView, kGroups, kToggleFavorite };
    void build_groups();
    // Rebuilds the groups (view or filter changed) and finds the focused car again.
    void regroup();
    void enter_group(int g, int pos);
    bool filtering() const { return bool(allowed_); } // always only allowed cars; no switch
    void set_pos(int pos);
    void set_paint(int paint);
    Result pointer_actions();
    Result footer_action(int which);
    void render_groups(Ui& ui);
    void render_cars(Ui& ui);
    void render_tabs(Ui& ui, float y);

    PickerSide* side_ = nullptr;
    const std::vector<PickerCar>* cars_ = nullptr;
    std::function<std::string(int, int)> note_;
    std::function<bool(int)> allowed_;
    std::vector<Group> groups_;
    bool by_class_ = false;
    bool has_classes_ = false; // a car in a class list: the class page is offered
    bool in_group_ = false;
    bool from_groups_ = false; // the car page was reached from the maker / class page: back returns there (else it leaves)
    bool on_groups_button_ = false; // the pad's cursor is on the button above the colors
    int group_ = 0, pos_ = 0; // focused group, focused car within it
    int car_ = 0, paint_ = 0;
    int group_scroll_ = 0;  // first row of tiles shown
    float strip_x_ = 0;     // eased strip scroll (UI units)
    float paint_y_ = 0;     // eased paint column scroll (slots)
    int pulse_ = 0;         // frames since the last move (the focused icon's pulse)
    int drag_pos_ = -1;     // the strip's position when a drag along it began (-1: no drag)
    int drag_group_ = -1;   // the grid's focus when a vertical drag began (-1: no drag)
    int drag_paint_ = -1;   // the paint when a vertical drag on the colours began (-1: no drag)
    std::vector<std::string> section_labels_;
    std::function<void(int)> on_section_;
    float wheel_ = 0;       // mouse wheel steps not yet used (trackpads scroll in fractions)
    PointerInput pointer_;
    HitList hits_;
};

class CoursePages {
public:
    enum class Result { None, Chosen, Cancelled };
    // `length_m(label)`: the course length in metres (0 = unknown). `side` and `courses` must outlive the page while open.
    void open(PickerSide& side, const std::vector<PickerCourse>& courses, int selected, std::function<u32(const std::string&)> length_m);
    Result update();
    void render(Ui& ui);
    void event(const SDL_Event& e) { pointer_.event(e); }
    bool clickable(float x, float y) const { return hits_.at(x, y) != nullptr; } // Screen::clickable
    int course() const { return sel_; }
    // The header's hint and the footer's way back.
    void set_labels(std::string hint, std::string back) { hint_ = std::move(hint), back_ = std::move(back); }

private:
    enum Hit { kStrip, kStripArrow, kFooter };
    void select(int to);
    PickerSide* side_ = nullptr;
    const std::vector<PickerCourse>* courses_ = nullptr;
    std::function<u32(const std::string&)> length_m_;
    std::string hint_ = "The host chooses the course", back_ = "{Triangle}: back to the lobby";
    int sel_ = 0, prev_ = -1;
    float strip_x_ = 0;
    int pulse_ = 0, fade_ = 0; // frames since the last move
    int drag_sel_ = -1;        // the selection when a drag along the strip began
    float wheel_ = 0;
    PointerInput pointer_;
    HitList hits_;
};

} // namespace gt3r
