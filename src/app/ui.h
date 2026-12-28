#pragma once

#include "app/ui_font.h"
#include "input/virtual_pad.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_render.h>

#include <array>
#include <cmath>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace gt3r {

// Tiny immediate-mode drawing helpers for the frontend (our own screens, not
// the game's menus). Text uses the embedded Barlow font (see ui_font.h), or
// SDL's 8x8 debug font if that cannot be loaded.
struct Color {
    u8 r, g, b, a = 255;
};

namespace colors {
constexpr Color kText{230, 230, 235};
constexpr Color kDim{140, 140, 150};
constexpr Color kAccent{255, 196, 40};
constexpr Color kGood{90, 210, 120};
constexpr Color kBad{240, 90, 80};
constexpr Color kPanel{28, 30, 38};
constexpr Color kHighlight{52, 58, 82};
constexpr Color kBackground{14, 15, 20};
constexpr Color kOutline{78, 86, 118};
} // namespace colors

// Button prompts in our screens' text: a token in braces, "{Cross}: choose", draws as the button
// the player presses for that pad button on the controller in use (a PlayStation, Xbox or
// Nintendo pad's button, a keyboard key), from the table App sets every frame
// (app/button_prompts.h). Tokens are the pad's buttons by the DualShock 2's names, plus
// {Up/Down}, {Left/Right}, {Arrows} (the four directions), {LStick} and {RStick} (the sticks: the
// keys bound to their directions while the prompts show the keyboard). "{Select|Delete}" is a key the
// screen reads itself: Select's prompt, but that key (an SDL scancode name) while the prompts show
// the keyboard. Other text in braces stays as it is.
enum class Prompt : u8 {
    Cross, Circle, Square, Triangle, L1, R1, L2, R2, L3, R3, Start, Select,
    Up, Down, Left, Right, UpDown, LeftRight, Arrows, LStick, RStick,
    Count
};
constexpr size_t kPromptCount = static_cast<size_t>(Prompt::Count);
// What each token draws: UTF-8 text, PromptFont glyphs as ui_font::prompt_glyph(). `keyboard`:
// they show the keyboard's keys.
struct PromptTable {
    std::array<std::string, kPromptCount> text;
    bool keyboard = false;
};
std::string_view prompt_token(Prompt p); // "Cross", "Up/Down"

// Rectangle in UI units.
struct UiRect {
    float x = 0, y = 0, w = 0, h = 0;
    float right() const { return x + w; }
    float bottom() const { return y + h; }
    bool contains(float px, float py) const { return px >= x && px < x + w && py >= y && py < y + h; }
};

// Revisited pages use the full safe landscape area. The game's own picture,
// driving controls and tools with fixed coordinates keep their own layout.
enum class MenuTitle { GT3, GT4, TT };
enum class MenuDevice { Auto, Touch, Keyboard, Controller };
struct MenuPalette {
    Color deep, dark, panel, ink, muted, bright, edge;
    Color chrome, surface, select, select_end, primary;
    Color paper, light, text, faint, key, danger, line;
};
const MenuPalette& menu_palette(MenuTitle title);

// Last deliberate input. A contact keeps its original coordinate system
// until release, even when the player switches to a pad mid-gesture.
class MenuDevices {
public:
    void event(const SDL_Event& e);
    MenuDevice current(bool phone, bool controller) const;
private:
    MenuDevice device_ = MenuDevice::Auto, pending_ = MenuDevice::Auto;
    std::vector<SDL_FingerID> fingers_;
    bool mouse_down_ = false;
};

class Ui {
public:
    static constexpr int kWidth = 640; // logical resolution of the game and tool screens
    static constexpr int kHeight = 360;
    // Height of a line of text: text(x, y) puts capitals in y .. y + kChar
    // (descenders reach ~2 units lower). Also the debug font's glyph width;
    // measure proportional text with text_width().
    static constexpr int kChar = 8;
    static constexpr float kBodyEm = 11;  // body text size (units per em)
    static constexpr float kTitleCap = 7; // text_big(): capital height per scale step

    // Blending is enabled so colours with alpha < 255 draw translucent
    // (e.g. panels over a 3D view).
    explicit Ui(SDL_Renderer* r, MenuTitle title = MenuTitle::GT3);
    SDL_Renderer* renderer() const { return r_; }

    // Layout of the frame being drawn. Tool screens get the fixed 640x360
    // letterboxed space; the game's screens (Screen::follows_aspect) the game
    // area, 360 tall and as wide as Settings -> Display -> Aspect ratio makes
    // it (640 at 16:9, 480 at 4:3, the window's shape with fill). Screens with
    // Screen::landscape_ui() (setup, settings, the tool screens) get the whole
    // window sized for the menu device (landscape_layout); Screen::adaptive_ui()
    // the whole window at an integer pixel scale chosen for a readable text size.
    // Both lay themselves out with width()/height() and safe() (the part clear of
    // display cutouts and rounded corners).
    void set_layout(float w, float h, UiRect safe, bool touch) { w_ = w, h_ = h, safe_ = safe, touch_ = touch, menu_device_ = MenuDevice::Auto; }
    float width() const { return w_; }
    float height() const { return h_; }
    // The game's 4:3 picture (its menus, movies) in the middle of the layout, full height.
    UiRect picture43() const { return {(w_ - h_ * 4 / 3) / 2, 0, h_ * 4 / 3, h_}; }
    const UiRect& safe() const { return safe_; }
    // Finger-sized targets (phones and tablets).
    bool touch() const { return touch_; }

    MenuTitle title() const { return title_; }
    const MenuPalette& palette() const { return menu_palette(title_); }
    bool landscape() const { return menu_device_ != MenuDevice::Auto; }
    MenuDevice menu_device() const { return menu_device_; }
    // Window units are used for insets, physical pixels for render scaling.
    void landscape_layout(int pw, int ph, int ww, int wh, SDL_FRect safe, MenuDevice device, float density);
    float row_height() const { return touch_ ? 46.0f : 29.0f; }
    float header_height() const { return touch_ ? 48.0f : 44.0f; }
    float footer_height() const { return touch_ ? 0.0f : 28.0f; }

    // Proportional label fitted within a hit area. Align 0 = left, 0.5 = center, 1 = right.
    void label(UiRect box, std::string_view text, float em, Color c, float align = 0, FontFace face = FontFace::Body);
    static float measure(std::string_view text, float em, FontFace face = FontFace::Body);
    void gradient(UiRect box, Color a, Color b, bool vertical = false);
    void selection(UiRect box, bool pressed = false);
    void clear();
    void text(float x, float y, std::string_view s, Color c = colors::kText);
    void text_right(float right, float y, std::string_view s, Color c = colors::kText);
    void text_center(float y, std::string_view s, Color c = colors::kText);       // centred in width()
    void text_center_in(float x, float w, float y, std::string_view s, Color c = colors::kText);
    // Title type (Barlow Condensed) with capitals in y .. y + kChar * scale.
    void text_big(float x, float y, std::string_view s, int scale, Color c = colors::kText);
    // Fixed-pitch text (hex dumps, tables): each character centred in a
    // kMonoCell-wide cell.
    static constexpr float kMonoCell = 7;
    void text_mono(float x, float y, std::string_view s, Color c = colors::kText);
    // Width of text() (scale 1) or text_big() at `scale`.
    static float text_width(std::string_view s, int scale = 1);
    // `s` split into lines at most `width` units wide (at spaces; words longer
    // than a line are cut).
    static std::vector<std::string> wrap(std::string_view s, float width);
    // `s` fitted into `width` units by replacing its middle with "..." (keeps
    // the start and the file name end of long paths).
    static std::string elide(std::string_view s, float width);
    // `s` fitted into `width` units by cutting its end ("...").
    static std::string clip(std::string_view s, float width);
    // Button prompts (Prompt): what the tokens draw from now on, and `s` with its tokens replaced
    // (text(), text_width() and the fitting functions above do this themselves). Until the first
    // set_prompts(), and when PromptFont is unavailable, PlayStation buttons by name.
    static void set_prompts(const PromptTable& t);
    static std::string expand_prompts(std::string_view s);
    static bool prompts_keyboard(); // the prompts show the keyboard's keys (PromptTable::keyboard)
    // Rounded rectangle, filled or as an outline `t` units thick.
    void fill_round(float x, float y, float w, float h, float r, Color c);
    void frame_round(float x, float y, float w, float h, float r, float t, Color c);
    void fill_circle(float cx, float cy, float r, Color c);
    // A push button: `primary` is the accent-filled main action. Under the VR controller's
    // pointer (set_pointer) it shows focused.
    void button(const UiRect& r, std::string_view label, bool focused, bool pressed, bool primary = false);
    // The VR controller's pointer (App::xr_pointer), for the buttons' and tabs' hover look.
    void set_pointer(bool on, float x, float y) { pointer_on_ = on, pointer_x_ = x, pointer_y_ = y; }
    // A button of the screen's own that a finger reaches before the on-screen touch controls
    // drawn over it (the footer's actions: "back" at the bottom right sits under the menu
    // layout's Cross on 16:9 screens). Kept for the frame; clear() starts over.
    void touch_first(const UiRect& r) { touch_first_.push_back(r); }
    const std::vector<UiRect>& touch_first() const { return touch_first_; }
    // Thin vertical scroll indicator for a list `view` showing `offset`..+view.h of `content` height.
    void scrollbar(const UiRect& view, float content, float offset);
    void fill(float x, float y, float w, float h, Color c);
    void frame(float x, float y, float w, float h, Color c);
    // Horizontal 0..1 bar.
    void bar(float x, float y, float w, float h, float v, Color c);
    void header(std::string_view title, std::string_view hint);
    void footer(std::string_view hint);
    // Settings-style widgets. Sizes follow touch(): finger-sized on phones.
    // A tab of a tab bar at (x, y), `h` tall; returns its width. Under the VR pointer it shows
    // focused.
    float tab(float x, float y, float h, std::string_view label, bool active, bool focused);
    float tab_width(std::string_view label) const { return std::ceil(text_width(label)) + (touch_ ? 20 : 16); }
    // ON/OFF switch vertically centred on `cy`; toggle_width() wide.
    void toggle_pill(float x, float cy, bool on, bool enabled = true);
    float toggle_width() const { return touch_ ? 52.0f : 46.0f; }
    // Slider track with a fill and a knob, vertically centred on `cy`; `v` 0..1.
    void slider(float x, float cy, float w, float v, bool focused, bool enabled = true);
    // Small outlined tag ("RESTART") at (x, y); returns its width.
    float tag(float x, float y, std::string_view label, Color c);
    // Draws a list with a highlighted row; scrolls to keep `selected` visible.
    // Returns the index of the first visible row.
    int list_window(int count, int selected, int rows);

private:
    SDL_Renderer* r_;
    std::unique_ptr<UiFontRenderer> font_;
    float w_ = kWidth, h_ = kHeight;
    UiRect safe_{0, 0, kWidth, kHeight};
    MenuTitle title_;
    MenuDevice menu_device_ = MenuDevice::Auto;
    bool touch_ = false;
    bool pointer_on_ = false;
    float pointer_x_ = 0, pointer_y_ = 0;
    std::vector<UiRect> touch_first_;
};

// `s` split into lines of at most `max_chars` characters at spaces (words
// longer than a line are cut). Ui::wrap() measures the drawn width instead.
std::vector<std::string> wrap_text(std::string_view s, size_t max_chars);

// One pointer (mouse with the left button, or a finger) as press / move /
// release, for tap-and-drag handling. Mouse events SDL synthesizes from
// touches and touch events synthesized from the mouse are ignored, so each
// physical action is seen once. `e` must be in render coordinates.
struct PointerEvent {
    enum class Kind : u8 { None, Down, Move, Up } kind = Kind::None;
    float x = 0, y = 0;
    u64 id = 0; // 0: mouse, else finger id + 1
    bool canceled = false;
};
PointerEvent pointer_event(const SDL_Event& e);

// Tap-or-drag gesture on a list: a press turns into a tap on release, or
// into a drag once the pointer moves more than a few units (then the list
// scrolls and the release is not a tap). Only the first pointer counts.
class Gesture {
public:
    enum class Result : u8 { None, Down, Tap, DragStart, Drag, Up };
    Result feed(const SDL_Event& e);
    bool active() const { return active_; }
    bool canceled() const { return canceled_; }
    bool dragging() const { return dragging_; }
    float x() const { return x_; }
    float y() const { return y_; }
    float start_x() const { return sx_; }
    float start_y() const { return sy_; }
    void cancel() { active_ = dragging_ = false; }

private:
    bool active_ = false, dragging_ = false, canceled_ = false;
    u64 id_ = 0;
    float x_ = 0, y_ = 0, sx_ = 0, sy_ = 0;
};

// Clickable areas of a page, recorded while it draws (UI units), for pointer input.
struct HitArea {
    UiRect r;
    int id = 0, arg = 0;
};
class HitList {
public:
    void clear() { areas_.clear(); }
    void add(const UiRect& r, int id, int arg = 0) { areas_.push_back({r, id, arg}); }
    // The area under (x, y); the one added last (drawn on top) first. Null when none.
    const HitArea* at(float x, float y) const;

private:
    std::vector<HitArea> areas_;
};

// Pointer input for pages with clickable areas: the mouse, fingers, and the VR controller's
// pointer (which App::xr_pointer sends as mouse events). Fed from Screen::on_event (UI
// coordinates) and read in update():
//  - Hover: a mouse or VR pointer moved (no button held). Pages focus what it is over, so one
//    click chooses. A finger has no hover. Revisited pages choose on the first tap.
//  - Press (opt-in): contact began. Show feedback, but wait for Click to activate.
//  - Click: a press and release that did not drag.
//  - Drag / DragEnd: the press moved more than a few units (now, and where it started).
//  - Wheel: mouse wheel steps (+ = up / away from the user) at the pointer.
//  - Back: the right mouse button.
class PointerInput {
public:
    struct Action {
        enum class Kind : u8 { Hover, Click, Drag, DragEnd, Wheel, Back, Press } kind = Kind::Hover;
        float x = 0, y = 0;   // where (Drag: the pointer now)
        float sx = 0, sy = 0; // Drag: where the press started
        float wheel = 0;      // Wheel: steps
        bool finger = false;  // a touch
        bool canceled = false; // end without activating or coasting
        u64 timestamp = 0;     // SDL event time (ns), zero for scripted input
    };
    // Press notifications are opt-in for pages with pressed states and momentum.
    void event(const SDL_Event& e, bool presses = false);
    // A live list must keep the rows under a press through the frame that consumes its release.
    bool contact_pending() const {
        if (gesture_.active()) return true;
        for (const auto& a : actions_)
            if (a.kind == Action::Kind::Click) return true;
        return false;
    }
    std::vector<Action> take() { return std::exchange(actions_, {}); }
    void clear() {
        actions_.clear();
        gesture_.cancel();
    }
    // Where the mouse / VR pointer last was (hover highlights); false after a touch, or when it
    // left the window.
    bool hover_pos(float& x, float& y) const {
        x = hx_, y = hy_;
        return hover_known_;
    }

private:
    Gesture gesture_;
    bool finger_ = false;
    std::vector<Action> actions_;
    bool hover_known_ = false;
    float hx_ = 0, hy_ = 0;
};

// Tap/click position in UI coordinates if `e` is a primary press (left mouse
// button or a finger; mouse events synthesized from touches are ignored).
// `e` must already be converted to render coordinates (App does this).
bool pointer_down(const SDL_Event& e, float& x, float& y);

// UI point -> the game's menu layout coordinates (640x448, y up) in the 4:3 picture
// (Ui::picture43, where the game's menu screens draw). False outside the picture.
bool ui_to_menu(const Ui& ui, SDL_FPoint p, float& x, float& y);

// The mouse the VR controller's pointer sends its events as (App::xr_pointer).
constexpr SDL_MouseID kXrPointerMouse = SDL_MouseID(-3);
// Where the VR controller's pointer is, if `e` is its move with the trigger released. In a
// headset the ray is how a player aims, so pages focus what it is over: A then chooses what it
// points at. (Pages on PointerInput get this from its Hover.)
bool xr_hover(const SDL_Event& e, float& x, float& y);

// The VR controller's pointer on list pages that otherwise take only the pad (the jukebox, the
// movie theater, the car database, the time trial's lists): render() records the rows it drew,
// on_event() feeds the events, update() takes a hover (focus that row) and a click (choose it,
// as Cross).
class XrList {
public:
    struct Hit {
        int list = -1, row = -1; // row: the entry's index; -1 = none
        bool operator==(const Hit&) const = default;
    };
    void clear() { lists_.clear(); }
    // List `list` (several on a page tell apart): entries `first`.. (`count` of them) drawn `h`
    // apart from `y0`, between x0 and x1.
    void rows(int list, int first, int count, float x0, float x1, float y0, float h) {
        lists_.push_back({list, first, count, x0, x1, y0, h});
    }
    void event(const SDL_Event& e);
    Hit take_hover() { return held(std::exchange(hover_, Hit{})); }
    Hit take_click() { return held(std::exchange(click_, Hit{})); }
    // The first entry to show of `list`, given `centred` (Ui::list_window): the list holds
    // still while the entry the pointer chose is in view, so the row stays under it.
    int first(int list, int sel, int rows, int centred);

private:
    struct Rows {
        int list, first, count;
        float x0, x1, y0, h;
    };
    Hit at(float x, float y) const;
    Hit held(Hit h); // a taken hit: its list holds still at its drawn first entry
    std::vector<Rows> lists_;
    Hit hover_, click_, press_;
    int held_list_ = -1, held_first_ = 0;
};

// `s` shortened to at most `max_chars` characters by replacing its middle
// with "..." (keeps the start and the file name end of long paths). Never
// splits a UTF-8 sequence. Ui::elide() fits a width in UI units instead.
std::string elide_middle(std::string_view s, size_t max_chars);

// Edge-triggered, auto-repeating menu input on top of the virtual pad.
class MenuInput {
public:
    void update(const PadState& pad, double dt);
    double dt() const { return dt_; }
    bool pressed(PadButton b) const { return pressed_ & (1u << static_cast<unsigned>(b)); }
    bool held(PadButton b) const { return held_ & (1u << static_cast<unsigned>(b)); }
    // Up/Down/Left/Right with key-repeat, plus left stick as a d-pad.
    int vertical() const;
    int horizontal() const;
    void suppress() { suppress_ = true; } // ignore current holds (after rebinding)

private:
    u16 held_ = 0, pressed_ = 0;
    double dt_ = 1.0 / 60;
    double repeat_timer_[4] = {};
    bool suppress_ = false;
    u16 suppressed_ = 0;
};

} // namespace gt3r
