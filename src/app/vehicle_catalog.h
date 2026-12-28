#pragma once

#include "app/landscape.h"
#include "app/text_keyboard.h"

#include <optional>

namespace gt3r {
namespace overlay { class Host; }

// The index holds inexpensive sort/search fields and a stable source index.
// Models, parts, race rules and engine curves are only read for the open sheet.
struct VehicleRecord {
    size_t source = 0;
    std::string maker, model;
    int year = 0, power = 0, weight = 0;
    s64 price = 0;
    std::string price_text;
    bool fixed_finish = false;
};

// Separate a numeric magnitude from its unit without changing the disc's notation.
std::string catalog_unit(std::string value, std::string_view unit);

struct CatalogCurve {
    std::vector<float> rpm, power, torque;
    float limit = 0;
    std::string power_unit, torque_unit;
};

struct VehicleSheet {
    std::string origin, name, price;
    std::vector<std::string> measures;
    enum class Kind { Heading, Fact, Good, Bad, Rule, Note };
    std::optional<CatalogCurve> curve;
    bool empty() const { return lines_.empty(); }
    void heading(std::string name) { row(std::move(name), {}, Kind::Heading); }
    void row(std::string label, std::string value, Kind kind = Kind::Fact) {
        lines_.push_back({kind, std::move(label), std::move(value)});
        width_ = 0;
    }
    void note(std::string text) { row(std::move(text), {}, Kind::Note); }
    void draw_facts(Ui& ui, UiRect view, MenuScroll& scroll, bool specs, overlay::Host* overlays = nullptr) const;

private:
    struct Line { Kind kind; std::string label, value; };
    std::vector<Line> lines_;
    // Wrap once per sheet and width. The Events tab can contain hundreds of rules.
    struct Placed {
        float x, y, height, label_width, value_width;
        std::vector<std::string> label, value;
    };
    mutable std::vector<Placed> placed_;
    mutable float width_ = 0, height_ = 0, em_ = 0;
    mutable bool specs_ = false;
    void layout(float width, bool specs) const;
};

class VehicleCatalog {
public:
    enum class Edition { Cars, Prologue, Bikes };
    enum class Result { None, Back, Export, Wheels, ExportAll, Inspect, Ride, Paint };
    enum class Tab { Specs, Power, Parts, Events };
    enum class Sort { Maker, Name, Year, Power, Weight, Price };
    struct Action { Result result; std::string label; };
    ~VehicleCatalog();
    void load(std::vector<VehicleRecord> records, Edition edition, std::string power_unit);
    // Retain the chosen source across a reorder, a new search, or returning from the sheet.
    void filter(std::string query);
    void sort(Sort order, bool reverse);
    std::optional<size_t> source() const;
    size_t count() const { return order_.size(); }
    Tab tab() const { return tab_; }
    bool index() const { return index_; }
    bool in_sheet() const { return sheet_; }
    void event(const SDL_Event& e);
    void cancel();
    bool clickable(float x, float y) const;
    Result update(SDL_Window* window, const MenuInput& m, const std::vector<MenuAction>& pointer, double dt);
    // The game's choices for this vehicle. An empty list means no export.
    std::vector<Action> actions;
    std::string error, status;
    bool busy = false;
    void draw(Ui& ui, const VehicleSheet& details, overlay::Host* overlays = nullptr);

private:
    enum Hit { Back = 1, Search, Clear, Order, Layout, Export, Prev, Next, Entry, Section, Inspect, Ride, Paint };
    enum class Popup { Sort, Actions };
    const VehicleRecord& record(int i) const { return records_[order_[size_t(i)]]; }
    void reindex();
    void choose(int i, bool follow);
    void turn(int delta);
    void open_search(SDL_Window* window);
    void close_search();
    void draw_row(Ui& ui, UiRect r, int i);
    void draw_sheet(Ui& ui, UiRect r, const VehicleSheet& details, overlay::Host* overlays);
    void draw_list(Ui& ui, UiRect r);
    void draw_header(Ui& ui);
    void show_sort();
    Result activate(int action, int arg, SDL_Window* window);
    bool split() const { return !narrow_ && !index_; }
    bool bikes() const { return edition_ == Edition::Bikes; }
    bool can_paint() const { return bikes() && !order_.empty() && !record(selected_).fixed_finish; }
    int tabs() const { return bikes() ? 0 : edition_ == Edition::Prologue ? 2 : 4; }

    Edition edition_ = Edition::Cars;
    std::vector<VehicleRecord> records_;
    std::vector<size_t> order_;
    std::optional<size_t> selected_source_;
    int selected_ = 0, pressed_ = -1, toolbar_ = 0, columns_ = 1;
    bool reverse_ = false, index_ = false, narrow_ = false, sheet_ = false, focus_sheet_ = false, follow_ = true;
    std::string unit_, query_, edit_;
    Sort sort_ = Sort::Maker;
    Tab tab_ = Tab::Specs;
    std::vector<Sort> sorts_;
    MenuScroll list_, other_list_, body_;
    HitList hits_;
    MenuChoices options_;
    Popup popup_ = Popup::Sort;
    TextKeyboard keyboard_;
    SDL_Window* window_ = nullptr;
    TextKeyboard::Result typed_ = TextKeyboard::Result::None;
    bool typing_ = false;
    int shortcut_ = 0, jump_ = 0;
    std::vector<int> toolbar_keys_;
};

} // namespace gt3r
