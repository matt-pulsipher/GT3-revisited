#pragma once

// Shared race, editor and lobby pickers. Game data and the actual car
// preview come from PickerSide. The maker / class index, search, model list,
// paint sheet and course map are usable with a pad, a pointer or touch.
#include "app/landscape.h"
#include "app/menu_search.h"
#include "app/picker_stats.h"
#include "app/menu_widgets.h"
#include "app/course_pages.h"
#include "app/ui.h"

#include <SDL3/SDL_render.h>

#include <functional>
#include <optional>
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

struct PaintInfo {
    u32 rgb = 0; // bytes R, G, B
    std::string name;
};

// "ASTON MARTIN", "aston_martin" -> "astonmartin".
std::string maker_key(const std::string& s);

// What a game gives the pages. Rectangles in UI units; a picture is fitted (aspect kept) and centered, false when there is none.
class PickerSide : public CourseSide {
public:
    // The paints of a car: its own for a garage car, else its list. At least one.
    virtual std::vector<PaintInfo> paints(const PickerCar& c) = 0;
    virtual bool car_icon(const PickerCar& c, const SDL_FRect& dst, float alpha = 1, float bright = 1) = 0;
    // The car itself on the car page.
    virtual bool draw_car(Ui&, const SDL_FRect& dst, const PickerCar& c, int paint) = 0;
    // The car page's facts in order, label and value (an empty value is not shown).
    virtual std::vector<std::pair<std::string, std::string>> specs(const PickerCar& c) = 0;

    // Read once per editor picker, never for a lobby or a fitted garage car.
    virtual PickerStats stock(const PickerCar&) { return {}; }

    // A maker as its tile names it (default: "ASTON MARTIN" -> "Aston Martin"), its logo, its region (the tiles' order; -1:
    // none, last) and the region's flag. `garage_of`: whose garage ("GT Mode").
    virtual std::string maker_title(const std::string& maker);
    virtual bool maker_logo(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    virtual int maker_region(const std::string&) { return -1; }
    virtual bool region_flag(int, const SDL_FRect&, float alpha = 1) { return false; }
    virtual std::string garage_of() const { return "GT Mode"; }
    // The class page's classes 1 .. classes() (none: no class page), 0 the garage.
    virtual int classes() const { return 0; }
    virtual std::string class_name(int) const { return ""; }
    virtual bool class_logo(int, const SDL_FRect&, float alpha = 1) { return false; }

    virtual bool course_icon(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }

    // The player's favorite cars (a lobby's "Favorites only" rule; a garage car is none). `can_change_favorites`: the car
    // page's Select (or its button) adds the car or takes it away; else a favorite is only marked.
    virtual bool favorite(const PickerCar&) { return false; }
    virtual bool can_change_favorites() const { return false; }
    virtual void set_favorite(const PickerCar&, bool) {}
};

class CarPages {
public:
    enum class Result { None, Chosen, Cancelled };
    // Interactive pickers start at the index. Model is for the scripted
    // screenshot of the model list and has the same Back destination.
    enum class Entry { Makers, Model };
    // The standalone catalog also offers one list across all makers.
    // Editors can pick a model without changing its paint.
    struct Catalog {
        std::string title;
        bool bikes = false;
        bool colors = true;
        PickerFilter* filter = nullptr;
    };
    CarPages() = default;
    explicit CarPages(Catalog catalog) : catalog_(std::move(catalog)) {}
    // `side` and `cars` must outlive the pages while they are open. `note(i, paint)` gives a warning for a car (the lobby's
    // rules), "" when fine. `allowed(i)` (optional): whether the car may be chosen; the pages then offer to list only those.
    // selected = -1 for an empty slot, paint = -1 for a random event color.
    // Only an existing choice is pinned above the index.
    void open(PickerSide& side, const std::vector<PickerCar>& cars, int selected, int paint,
              std::function<std::string(int, int)> note, std::function<bool(int)> allowed = {},
              Entry entry = Entry::Makers);
    Result update();
    void render(Ui& ui);
    void event(const SDL_Event& e) { pointer_.event(e, true); if (!options_.active()) search_.event(e); }
    bool clickable(float x, float y) const;
    void close() { search_.close(); cancel_contact(); }
    void cancel_contact() { pointer_.clear(); models_.cancel(); index_.stop(); facts_.stop(); held_ = -1; }
    // The cars allowed changed (the lobby's rules or course): lists them again.
    void refresh() {
        if (cars_) regroup();
    }
    void show_groups(); // return to the maker or class index and clear Find
    int car() const { return car_; }
    int paint() const { return paint_; }
    // The class page instead of the maker page; only the allowed cars. Kept between opens.
    bool by_class() const { return by_class_; }
    void set_by_class(bool on) { by_class_ = on; }
    bool allowed_only() const { return allowed_only_; }
    void set_allowed_only(bool on) { allowed_only_ = on; }

private:
    struct Group {
        std::string maker, title; // maker "" = the garage (or a class)
        std::vector<int> cars;    // indices into cars_
        int region = -1;          // PickerSide::maker_region
        int cls = -1;             // class page: 1.., 0 = the garage; -1 on the maker page
    };
    enum Footer { kChoose, kBack, kToggleFilter, kSwitchView, kToggleFavorite, kPaint, kPrev, kNext, kSearch, kClear, kOptions };
    void build_groups();
    // Rebuilds the groups (view or filter changed) and finds the focused car again.
    bool regroup();
    void enter_group(int g, int pos);
    void reset_list();
    void render_current(Ui& ui, UiRect& body);
    bool filtering() const { return allowed_ && allowed_only_; }
    void set_pos(int pos);
    void set_paint(int paint);
    Result pointer_actions(std::span<const MenuAction> actions);
    Result footer_action(int which);
    void render_groups(Ui& ui);
    void render_cars(Ui& ui);
    void find();
    void filter(std::string query);

    PickerFilter* settings() const { return catalog_ ? catalog_->filter : nullptr; }
    bool listed(size_t i, const std::string& key, const PickerFilter* filter) const;
    void open_options(int row = 0);
    void choose_option(int row);
    std::vector<PickerFilter::Order> orders_;
    std::string summary() const;
    std::vector<PickerStats> stats_;
    MenuChoices options_;
    PickerFilter draft_;
    std::vector<std::string> fields_, values_;
    int editing_ = -1;

    bool bikes() const { return catalog_ && catalog_->bikes; }
    bool colors() const { return !catalog_ || catalog_->colors; }
    std::optional<Catalog> catalog_;
    PickerSide* side_ = nullptr;
    const std::vector<PickerCar>* cars_ = nullptr;
    std::function<std::string(int, int)> note_;
    std::function<bool(int)> allowed_;
    std::vector<Group> groups_;
    bool by_class_ = false, allowed_only_ = true;
    bool has_classes_ = false; // a car in a class list: the class page is offered
    bool in_group_ = false;
    int group_ = 0, pos_ = 0; // focused group, focused car within it
    int car_ = 0, paint_ = 0;
    int current_ = -1, current_paint_ = 0; // the committed choice before browsing
    bool random_paint_ = false;
    int paint_rows_ = 0; // instead of a one-model list
    MenuScroll index_, facts_;
    MenuList models_;
    MenuChoices paints_;
    MenuSearch search_;
    std::string query_;
    int cols_ = 2, held_ = -1;
    bool follow_ = true;
    PointerInput pointer_;
    HitList hits_;
};

} // namespace gt3r
