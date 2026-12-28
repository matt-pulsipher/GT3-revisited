#pragma once

// GT3's side of the car and course pages (app/lobby_pickers.h; docs/dev/ONLINE.md "Pickers"), with the disc's own art:
//
//   Car: the maker page has GT Mode's dealers (the makers' logos and flags by region, as cd/cd_<region> shows them), the class
//   page the arcade's classes C, B, A, S and rally cars with ar/select_class's logos; the cars are shown as the arcade car page
//   shows them: the strip of "<car>_mini" icons (ar/select_car), the car turning in the arcade showroom
//   (menu/showroom_single.fbi, the page's reflection map) and the paints (carcolor.db / carcolor.sdb).
//   Course: the arcade course page: the course's still (stream/course.ipic), its logo and map, the "<course>_mini" icons.
//
// Entries without disc art (courses the arcade lists lack, mod cars outside arcade mode) are drawn as text.

#include "app/lobby_pickers.h"
#include "base/bytes.h"

#include <SDL3/SDL_gpu.h>
#include <SDL3/SDL_render.h>

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace gt3r {

class App;
class Vfs;
namespace data {
class CarDatabase;
}
namespace game {
struct CarFacts;
class GtData;
}
namespace text {
class JisTable;
}

// How many cars a course's start grid holds (its road's grid slots, as the race reads them), 0 when it cannot be read.
int course_grid_size(const Vfs& vfs, const std::string& course);
// The most cars one of our own races (Quick race's custom race, mod events, online) holds on a course: kMaxFieldCars where
// the course has a start grid and racing lines (the places past its grid are made along its main line,
// race::FieldConfig::made_grid), else its grid's slots; 0 when it cannot be read.
constexpr int kMaxFieldCars = 32;
int course_field_size(const Vfs& vfs, const std::string& course);
// A course's lap length (metres; its road's header), 0 when its file cannot be read. (The event creator's point-to-point
// sections are shown in its metres.)
float course_lap_length(const Vfs& vfs, const std::string& course);
// The distance printed on the arcade course cards. No road load while scrolling.
u32 arcade_course_length(const game::GtData& data, const std::string& label);

// The database's cars this disc has a model for added to `cars`, sorted by name among themselves ("(mod)" after a mod car's).
void add_disc_cars(App& app, const data::CarDatabase& db, const text::JisTable& jis, std::vector<PickerCar>& cars);
// The arcade's class lists added to `cars` (the car page's classes: the cars as the arcade races them), every car of them,
// nothing locked. Labels this disc's region lacks cannot be built and are left out.
void add_arcade_cars(App& app, const data::CarDatabase& db, const game::GtData& gd, std::vector<PickerCar>& cars);
// The car page's classes for a course: every car on the class page of its class (game::car_class: its class list's, else by
// weight per power, a rally car on dirt), each car once: the stock car of an arcade car is there as that arcade car (and
// under its maker). `facts(i)`: car i's.
void assign_car_classes(std::vector<PickerCar>& cars, bool dirt, const std::function<const game::CarFacts&(int)>& facts);

// The disc art the lobby and the pickers draw, uploaded on first use.
class PickerArt {
public:
    PickerArt();
    ~PickerArt();
    void clear(); // reload the menus and stills after installing a course
    PickerArt(const PickerArt&) = delete;
    PickerArt& operator=(const PickerArt&) = delete;
    // Rectangles in UI units; the art is fitted (aspect kept) and centred. False when
    // there is no art for the name.
    bool car_icon(App& app, const std::string& car, const SDL_FRect& dst, float alpha = 1, float bright = 1);
    bool has_car_icon(App& app, const std::string& car);
    // The maker's logo from GT Mode's dealers (a tuner's from the tune shop).
    bool maker_logo(App& app, const std::string& maker, const SDL_FRect& dst, float alpha = 1);
    // The dealer region of a maker (0 Japan, 1 USA, 2 Germany, ... as GT Mode lists them;
    // -1 = none) and the region's flag.
    int maker_region(App& app, const std::string& maker);
    bool region_flag(App& app, int region, const SDL_FRect& dst, float alpha = 1);
    bool course_icon(App& app, const std::string& course, const SDL_FRect& dst, float alpha = 1);
    bool course_map(App& app, const std::string& course, const SDL_FRect& dst, float alpha = 1);
    bool course_logo(App& app, const std::string& course, const SDL_FRect& dst, float alpha = 1);
    // The course's still (640 x 448) filling `dst`, cropped to its aspect when `cover`.
    bool course_still(App& app, const std::string& course, const SDL_FRect& dst, bool cover, float alpha = 1);
    // The arcade class page's logo of class 1..5 (game::arcade_class_tag), 0 = the home garage.
    bool class_logo(App& app, int cls, const SDL_FRect& dst, float alpha = 1);
    // The arcade car page's showroom reflection map (its "car" element image), or null.
    struct Image {
        u32 width = 0, height = 0;
        const std::vector<u32>* rgba = nullptr;
    };
    Image reflection_map(App& app);

private:
    struct Art;
    struct Ref;
    void load(App& app);
    bool draw_ref(App& app, const Ref* r, const SDL_FRect& dst, float alpha, float bright = 1);
    SDL_Texture* texture(App& app, int scene, int image);

    bool loaded_ = false;
    std::unique_ptr<Art> art_;
    std::map<std::pair<int, int>, SDL_Texture*> textures_;
    std::map<std::string, SDL_Texture*> stills_;
};

// A car turning in the arcade showroom, drawn into a rectangle of the UI.
class CarTurntable {
public:
    CarTurntable();
    ~CarTurntable();
    CarTurntable(const CarTurntable&) = delete;
    CarTurntable& operator=(const CarTurntable&) = delete;
    // Shows `car` (database label) with paint index `paint`; the model loads once the
    // choice has rested a few frames (as the original's showroom waits for its load).
    // Returns false while the model is loading or when a 3D preview is unavailable.
    bool draw(App& app, const SDL_FRect& dst, const data::CarDatabase& db, const PickerCar& car, int paint,
              PickerArt& art);

private:
    struct State;
    std::unique_ptr<State> s_;
};

// The car page (app/lobby_pickers.h CarPages) with GT3's side.
class CarPicker {
public:
    CarPicker();
    ~CarPicker();
    using Result = CarPages::Result;
    // `art`, `cars` and `db` must outlive the picker while it is open (CarPages::open).
    void open(App& app, PickerArt& art, const data::CarDatabase& db, const std::vector<PickerCar>& cars, int selected,
              int paint, std::function<std::string(int, int)> note, std::function<bool(int)> allowed = {},
              CarPages::Entry entry = CarPages::Entry::Makers);
    // The player's favorite cars: whether a car is one, and changing it (the car page's Select).
    void set_favorites(std::function<bool(const PickerCar&)> is, std::function<void(const PickerCar&, bool)> set);
    // The cars' database, for paints() before the picker is opened.
    void set_database(const data::CarDatabase& db);
    // GT3's side for the other pages (the CPU cars' lineup), with `art`; it lives as long as the picker.
    PickerSide& side(App& app, PickerArt& art);
    Result update(App& app);
    void render(App& app, Ui& ui);
    void event(const SDL_Event& e) { pages_.event(e); }
    void close() { pages_.close(); }
    bool clickable(float x, float y) const { return pages_.clickable(x, y); }
    void refresh(App& app);
    void show_groups() { pages_.show_groups(); }
    int car() const { return pages_.car(); }
    int paint() const { return pages_.paint(); }
    bool by_class() const { return pages_.by_class(); }
    void set_by_class(bool on) { pages_.set_by_class(on); }
    bool allowed_only() const { return pages_.allowed_only(); }
    void set_allowed_only(bool on) { pages_.set_allowed_only(on); }

    // The paints of a car: its own for a garage car, else its model's list (one unnamed
    // grey paint when unknown).
    std::vector<PaintInfo> paints(App& app, const PickerCar& c) const;

private:
    struct Side;
    std::unique_ptr<Side> side_;
    CarPages pages_;
};

// The course page (CoursePages) with GT3's side.
class CoursePicker {
public:
    CoursePicker();
    ~CoursePicker();
    using Result = CoursePages::Result;
    void open(const std::vector<PickerCourse>& courses, int selected, std::function<u32(const std::string&)> length_m);
    Result update(App& app);
    void render(App& app, Ui& ui, PickerArt& art);
    void event(const SDL_Event& e) { pages_.event(e); }
    void close() { pages_.close(); }
    bool clickable(float x, float y) const { return pages_.clickable(x, y); }
    int course() const { return pages_.course(); }
    void set_origin(std::string name) { pages_.set_origin(std::move(name)); }

private:
    struct Side;
    std::unique_ptr<Side> side_;
    CoursePages pages_;
};

// The name of a car's strip icon ("<name>_mini" on ar/select_car): an arcade car's picture
// (GtData::ArcadeCar::image), else its label.
std::string car_icon_name(const PickerCar& c);

// Plays a named menu sound effect (sound/se.inf: "cursor", "ok", "cancel", "disable")
// when the menu SE option is on.
void picker_sound(App& app, const char* name);


} // namespace gt3r
