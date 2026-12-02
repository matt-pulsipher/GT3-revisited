#pragma once

#include "input/touch_controls.h"

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_rect.h>
#include <SDL3/SDL_render.h>

#include <functional>
#include <vector>

namespace gt3r {

class IniDocument;
class InputManager;
class Ui;
struct UiRect;

// App-side glue for the on-screen touch controls (input/touch_controls.h):
// routes SDL touch events in, feeds the result into player 1's virtual pad
// and draws the controls on top of the current screen.
class TouchOverlay {
public:
    void load(const IniDocument& config);
    void save(IniDocument& config) const { controls_.config().save(config); }

    // `e` must already be in UI coordinates (SDL_ConvertEventToRenderCoordinates).
    // Returns true when the event belongs to the overlay and must not reach
    // the screen (touches on a control and the mouse events SDL synthesizes
    // from them).
    // A touch that starts on one of `screen_first` (Ui::touch_first) is left to the screen.
    bool event(const SDL_Event& e, const std::vector<UiRect>& screen_first);
    // Call once per frame before InputManager::update(). `fade`: the screen only shows a race
    // being watched (Screen::touch_fades, TouchControls::set_fade).
    void update(double dt, TouchLayout layout, bool fade, InputManager& input);
    void render(Ui& ui);
    // Window area (window coordinates) clear of display cutouts and rounded
    // corners; the controls keep out of the rest. App sets it every frame.
    void set_safe_area(const SDL_FRect& r) { safe_window_ = r; }
    // Draws the driving layout with the current [touch] settings, scaled
    // into `box` (UI units of the current layout): the Settings preview.
    // The controls ignore the clip rect: pass `controls` = false while the
    // box is partly scrolled out of view.
    void draw_preview(Ui& ui, const UiRect& box, bool controls = true) const;
    // Part of the game area (0, 0)-(Ui::width(), Ui::height()) not covered by the touch
    // controls (UI units); the whole area while they are hidden. HUDs inset into it.
    TouchRect safe_area() const { return controls_.safe_area(); }
    // The visible controls' drawn bounds (TouchControls::control_bounds).
    std::vector<TouchRect> control_bounds() const { return controls_.control_bounds(); }
    // A screen's own button moved up clear of the visible controls (TouchControls::clear_above).
    TouchRect clear_above(TouchRect r) const { return controls_.clear_above(r); }
    // How far down a list in the columns x0..x1 may run, at most to `bottom`, and stay clear of the
    // visible controls (UI units): `bottom` while they are hidden.
    float clear_bottom(float x0, float x1, float bottom) const {
        return controls_.clear_above({x0, bottom - 1, x1 - x0, 1}).y + 1;
    }
    // How many of a list's `rows` rows (`pitch` apart from `top`, in the columns x0..x1) to show,
    // clear of the visible controls; at least one.
    int fit_rows(float x0, float x1, float top, float pitch, int rows) const {
        const float bottom = clear_bottom(x0, x1, top + float(rows) * pitch);
        while (rows > 1 && top + float(rows) * pitch > bottom) --rows;
        return rows;
    }
    // The layout editor: lays `c` out on the window's edges and cutouts as render() does the
    // overlay, then calls draw(dx, dy) with the renderer drawing in UI units across the
    // whole window, letterbox bars included: UI point (x, y) is drawn at (x + dx, y + dy).
    // Needs a letterboxed screen (Screen::adaptive_ui() false).
    void draw_whole_window(Ui& ui, TouchControls& c, const std::function<void(float dx, float dy)>& draw) const;
    // The same without controls: a screen's own button in the window's bar beside the game area.
    void draw_whole_window(Ui& ui, const std::function<void(float dx, float dy)>& draw) const;

    TouchControls& controls() { return controls_; }

private:
    TouchControls controls_;
    SDL_FRect safe_window_{0, 0, 0, 0};
    bool swallow_mouse_ = false;
};

// The controls of `c` as the overlay draws them, shifted by (dx, dy) UI units; hidden ones left out.
void draw_touch_controls(Ui& ui, const TouchControls& c, float dx, float dy);

// Clips drawing to the whole window, in the renderer's coordinates as they are now (the logical
// presentation off), for drawing in the bars beside the game area; clear it after. SDL's GPU
// renderer keeps the scissor of the viewport it had when a clip was turned off and something
// was drawn (the pause window's art, then the song under it), so without a clip of their own
// the touch controls in the bars were cut off at the race picture's edges.
void clip_to_whole_window(SDL_Renderer* r);

} // namespace gt3r
