#pragma once

// Native Revisited menus. All geometry, including the hit areas recorded for
// the next update, is in Ui::safe() coordinates. No game menu assumptions.
#include "app/ui.h"

#include <algorithm>
#include <span>
#include <optional>
#include <functional>

namespace gt3r {

using MenuAction = PointerInput::Action;

UiRect intersect(UiRect a, UiRect b);
UiRect inset(UiRect area, float dx, float dy = 0);
// Start an orbit/pinch only inside the view. Motion and release are still
// delivered outside it, so the camera can finish a gesture it owns.
bool menu_view_event(UiRect view, const SDL_Event& e);

// Clip nested list panes without dropping a previous renderer clip.
class MenuClip {
public:
    MenuClip(Ui& ui, UiRect area);
    ~MenuClip();
    MenuClip(const MenuClip&) = delete;
    MenuClip& operator=(const MenuClip&) = delete;
private:
    SDL_Renderer* renderer_;
    SDL_Rect old_{};
    bool clipped_;
};

// Scroll in pixels, independent of the highlighted row. The pane containing
// the *start* of the gesture owns it through release, even over another pane.
class MenuScroll {
public:
    void layout(UiRect view, float content, float pitch);
    void tick(double dt);
    // True when consumed (including the tap that arrests a fling).
    bool input(const MenuAction& a);
    void show(float top, float height);
    void show_row(int i) { show(float(i) * pitch_, pitch_); }
    void page(int direction);
    void jump(float offset) { stop(); offset_ = std::clamp(offset, 0.0f, limit()); }
    void stop() { dragging_ = braking_ = false; velocity_ = 0; }
    float offset() const { return offset_; }
    float limit() const { return std::max(0.0f, content_ - view_.h); }
    // Whole-page pitches (e.g. 284 / 7) can put the edge a tiny fraction
    // of a pixel inside its neighbour. Do not count that as a visible row.
    int first() const { return int((offset_ + 0.001f) / pitch_); }
    int end() const { return int(std::ceil((offset_ + view_.h - 0.001f) / pitch_)); }
    UiRect row(int i) const { return {view_.x, view_.y + float(i) * pitch_ - offset_, view_.w, pitch_}; }
    int at(float x, float y) const;
    UiRect view() const { return view_; }
    void draw(Ui& ui, bool paper = false) const;
    bool dragging() const { return dragging_; }
private:
    UiRect view_{};
    float content_ = 0, pitch_ = 1, offset_ = 0;
    float velocity_ = 0, origin_ = 0, elapsed_ = 0;
    u64 sample_ = 0;
    bool dragging_ = false, braking_ = false;
};

// A uniform list with independent scroll and focus. The screen owns its
// data and can draw a custom row without duplicating the gesture rules.
class MenuList {
public:
    using Paint = std::function<void(int, UiRect, bool selected, bool pressed)>;
    int selected = 0;
    int update(const MenuInput& m, std::span<const MenuAction> actions, double dt, int count, int jump = 10);
    void draw(Ui& ui, UiRect area, int count, const Paint& paint, bool paper = false, float pitch = 0);
    void focus(int i) { selected = i; follow_ = true; }
    int at(float x, float y) const { return scroll_.at(x, y); }
    void cancel() { scroll_.stop(); hover_ = pressed_ = -1; }
    void reset(int i = 0) { scroll_ = {}; cancel(); focus(i); }
private:
    MenuScroll scroll_;
    bool follow_ = true;
    float height_ = 0;
    int pressed_ = -1, hover_ = -1;
};

// The area between the header and the device-specific footer.
UiRect menu_body(const Ui& ui);
// Keep a whole number of car or course names in the desktop list.
float picker_pitch(const Ui& ui, float height);
// Non-interactive controller heading. Focus stays in the content.
// The return value is the right edge of the breadcrumb.
float menu_path(Ui& ui, std::string_view parent, std::string_view page, std::string_view detail = {});
void menu_header(Ui& ui, std::string_view title, std::string_view hint, UiRect* back = nullptr,
                 std::string_view back_text = "Back", float end = 0);
void menu_button(Ui& ui, UiRect box, std::string_view label, bool active = false, bool primary = false);
void menu_row(Ui& ui, UiRect box, std::string_view label, std::string_view value, bool selected,
              bool paper = false, bool enabled = true, bool pressed = false);
void menu_note(Ui& ui, UiRect area, std::string_view message, bool error = false);
void menu_footer(Ui& ui, std::string_view hint);

// A short, scrollable section list on the left of a settings or editor page.
class MenuSections {
public:
    int input(std::span<const MenuAction> actions, double dt);
    // Page shortcuts, after dialogs and text fields have had their input.
    // Tab returns a direction. Escape leaves nested pages to their own Back handler.
    int key_event(const SDL_Event& e, MenuInput& menu, bool nested = false);
    bool focused = false;
    UiRect draw(Ui& ui, UiRect body, std::span<const char* const> names, int current);
    void reset() { *this = {}; }
    bool contains(float x, float y) const { return scroll_.at(x, y) >= 0; }
private:
    MenuScroll scroll_;
    int current_ = -1, pressed_ = -1;
    float height_ = 0;
};

// The surface drawn and the surface hit are described together. Headings
// and read-only facts can be closer together than interactive rows.
struct MenuField {
    enum class Style { Heading, Fact, Action, Choice, Slider, Switch };
    Style style;
    std::string_view label, value, tag{};
    bool enabled = true, bad = false, other = false, steps = false;
    float fraction = 0;
    std::optional<Color> value_color{};
    struct Place {
        UiRect r, back, forward, track, more, value;
        int row = 0;
    };
    Place draw(Ui& ui, UiRect r, bool selected, bool pressed, int row, bool paper = true) const;
};

// A slider waits for a tap or horizontal motion. Once either axis wins,
// ownership stays with it, including outside the row. The reported row is
// the one the screen painted, independent of any row's title or callback.
class MenuFields {
public:
    using Place = MenuField::Place;
    enum class Kind { None, Hover, Activate, Less, More, Options, Slide };
    struct Hit {
        Kind kind = Kind::None;
        int row = -1;
        float fraction = 0;
        bool value = false;
    };
    std::vector<Place> places;
    Hit input(const MenuAction& a, MenuScroll& scroll, int pinned = -1);
    const Place* at(float x, float y, const MenuScroll& scroll, int pinned = -1) const;
    int pressed() const { return held_; }
    void cancel() { held_ = dragging_ = -1; }
private:
    int held_ = -1, dragging_ = -1;
};

// Draw a wrapped message above the footer, returning the remaining space.
UiRect menu_message(Ui& ui, UiRect body, std::string_view message, bool error = false, int lines = 3);
void menu_dialog(Ui& ui, std::string_view title, std::span<const std::string> lines,
                 std::string_view no, std::string_view yes, bool affirmative, UiRect& cancel, UiRect& accept, MenuScroll* scroll = nullptr);

// Updates can also appear over a disc menu with its own logical layout.
void menu_update_prompt(Ui& ui, std::string_view title, std::string_view body, bool notes, int ok,
                        int focus, std::span<UiRect, 3> targets);

// A choice or action list over the current page. The caller owns the result
// and the options, so no callbacks outlive a screen's rebuilt data.
class MenuChoices {
public:
    void open(std::string heading, std::vector<std::string> options, int selected = 0);
    bool active() const { return !options_.empty(); }
    bool clickable(float x, float y) const { return back_.contains(x, y) || scroll_.at(x, y) >= 0; }
    void close() { options_.clear(); scroll_.stop(); }
    // -2 waiting, -1 closed, otherwise the chosen index.
    int update(const MenuInput& m, std::span<const MenuAction> actions, double dt);
    void draw(Ui& ui, std::span<const Color> chips = {});
private:
    MenuScroll scroll_;
    std::vector<std::string> options_;
    std::string heading_;
    UiRect box_{}, back_{};
    int selected_ = 0;
    bool follow_ = true;
};

} // namespace gt3r
