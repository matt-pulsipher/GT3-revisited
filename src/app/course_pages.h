#pragma once

// Course selection for the race setup, event editor and online lobby.
// Only the host application knows where the disc or mod pictures live.
#include "app/menu_search.h"

namespace gt3r {

struct PickerCourse {
    std::string label, name;
    int grid = 0; // optional capacity, including the player
};

class CourseSide {
public:
    virtual ~CourseSide() = default;
    virtual SDL_Renderer* renderer() = 0;
    virtual const MenuInput& menu() = 0;
    virtual void sound(const char* name) = 0;
    // Some discs supply only stills. Leave the full width for the photo
    // and put the figures below it when there is no separate graphic.
    virtual bool course_has_diagram(const std::string&) { return true; }
    virtual bool course_map(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    virtual bool course_logo(const std::string&, const SDL_FRect&, float alpha = 1) { return false; }
    // The course's picture filling `dst`, cropped to its aspect when `cover`.
    virtual bool course_still(const std::string&, const SDL_FRect&, bool cover, float alpha = 1) { return false; }
};

class CoursePages {
public:
    enum class Result { None, Chosen, Cancelled };
    // `length_m(label)`: the course length in metres (0 = unknown). `side` and `courses` must outlive the page while open.
    void open(CourseSide& side, const std::vector<PickerCourse>& courses, int selected, std::function<u32(const std::string&)> length_m);
    Result update();
    void render(Ui& ui);
    void close() { search_.close(); cancel_contact(); }
    void cancel_contact() { pointer_.clear(); index_.list.cancel(); }
    void event(const SDL_Event& e) { pointer_.event(e, true); search_.event(e); }
    bool clickable(float x, float y) const;
    int course() const { return sel_; }
    void set_origin(std::string name) { origin_ = std::move(name); }

private:
    enum Hit { kBack, kChoose, kSearch, kClear };
    void filter(std::string query);
    void draw_course(Ui& ui, UiRect sheet);
    CourseSide* side_ = nullptr;
    const std::vector<PickerCourse>* courses_ = nullptr;
    std::function<u32(const std::string&)> length_m_;
    std::string origin_ = "Online battle";
    int sel_ = 0;
    MenuIndex index_;
    MenuSearch search_;
    PointerInput pointer_;
    HitList hits_;
};

} // namespace gt3r
