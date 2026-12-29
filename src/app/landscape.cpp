#include "app/landscape.h"

#include <SDL3/SDL_keyboard.h>
#include <SDL3/SDL_video.h>

namespace gt3r {

const MenuPalette& menu_palette(MenuTitle title) {
    static constexpr MenuPalette gt4{
        {9,23,43}, {16,35,62}, {25,47,77}, {245,249,255}, {163,184,208}, {143,212,255}, {255,207,66},
        {32,65,108}, {21,45,76}, {45,128,207}, {16,72,138}, {21,89,174},
        {249,251,253}, {232,238,244}, {25,37,54}, {80,100,121}, {19,97,177}, {173,23,41}, {159,173,192,100}};
    static constexpr MenuPalette gt3{
        {10,10,28}, {17,19,45}, {36,38,78}, {251,251,255}, {180,184,216}, {255,191,54}, {255,190,39},
        {48,47,112}, {32,36,80}, {142,15,25}, {211,48,10}, {172,37,21},
        {24,27,57}, {35,38,74}, {247,248,255}, {178,187,220}, {255,179,56}, {255,132,104}, {150,155,196,60}};
    static constexpr MenuPalette tt{
        {17,18,21}, {25,27,30}, {51,55,59}, {255,255,255}, {183,186,190}, {255,150,150}, {255,255,255},
        {56,59,61}, {46,49,52}, {149,17,21}, {194,30,36}, {170,21,29},
        {252,252,252}, {230,231,232}, {23,25,28}, {86,91,96}, {173,29,32}, {174,23,37}, {23,26,30,48}};
    return title == MenuTitle::GT4 ? gt4 : title == MenuTitle::TT ? tt : gt3;
}

MenuDevice MenuDevices::current(bool phone, bool controller) const {
    if (device_ != MenuDevice::Auto && (device_ != MenuDevice::Controller || controller)) return device_;
    return controller ? MenuDevice::Controller : phone ? MenuDevice::Touch : MenuDevice::Keyboard;
}

void MenuDevices::event(const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_FINGER_DOWN:
        if (e.tfinger.touchID == SDL_MOUSE_TOUCHID) return;
        fingers_.push_back(e.tfinger.fingerID);
        pending_ = MenuDevice::Touch;
        break;
    case SDL_EVENT_FINGER_UP:
    case SDL_EVENT_FINGER_CANCELED:
        if (e.tfinger.touchID == SDL_MOUSE_TOUCHID) return;
        std::erase(fingers_, e.tfinger.fingerID);
        break;
    case SDL_EVENT_MOUSE_MOTION:
        if (e.motion.which != SDL_TOUCH_MOUSEID && e.motion.which != kXrPointerMouse &&
            (std::abs(e.motion.xrel) >= 3 || std::abs(e.motion.yrel) >= 3))
            pending_ = MenuDevice::Keyboard;
        break;
    case SDL_EVENT_MOUSE_BUTTON_DOWN:
    case SDL_EVENT_MOUSE_BUTTON_UP:
        if (e.button.which == SDL_TOUCH_MOUSEID || e.button.which == kXrPointerMouse) return;
        if (e.button.button == SDL_BUTTON_LEFT) mouse_down_ = e.type == SDL_EVENT_MOUSE_BUTTON_DOWN;
        if (e.type == SDL_EVENT_MOUSE_BUTTON_DOWN) pending_ = MenuDevice::Keyboard;
        break;
    case SDL_EVENT_MOUSE_WHEEL:
        if (e.wheel.which != SDL_TOUCH_MOUSEID) pending_ = MenuDevice::Keyboard;
        break;
    case SDL_EVENT_KEY_DOWN:
        // Back, volume and media keys are system controls on phones.
        if (!e.key.repeat && (e.key.scancode < SDL_SCANCODE_MUTE ||
                              (e.key.scancode > SDL_SCANCODE_VOLUMEDOWN && e.key.scancode < SDL_SCANCODE_MODE))) {
            SDL_Window* window = e.key.windowID ? SDL_GetWindowFromID(e.key.windowID) : nullptr;
            if (!window || !SDL_TextInputActive(window)) pending_ = MenuDevice::Keyboard;
        }
        break;
    case SDL_EVENT_GAMEPAD_AXIS_MOTION:
        if (std::abs(int(e.gaxis.value)) < 18000) break; // ignore stick drift
        [[fallthrough]];
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_BUTTON_DOWN:
    case SDL_EVENT_JOYSTICK_HAT_MOTION: pending_ = MenuDevice::Controller; break;
    case SDL_EVENT_WINDOW_FOCUS_LOST:
    case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED:
    case SDL_EVENT_WINDOW_SAFE_AREA_CHANGED:
    case SDL_EVENT_WILL_ENTER_BACKGROUND:
        fingers_.clear();
        mouse_down_ = false;
        pending_ = device_;
        break;
    default: return;
    }
    if (fingers_.empty() && !mouse_down_) device_ = pending_;
}

void Ui::landscape_layout(int pw, int ph, int ww, int wh, SDL_FRect safe, MenuDevice device, float density) {
    if (pw <= 0 || ph <= 0 || ww <= 0 || wh <= 0) return;
    const bool touch = device == MenuDevice::Touch;
    // Keep touch close to one point/dp per unit, including on 4:3 tablets.
    // Preserve room for both panes on narrower desktop and controller displays.
    const float target = touch ? std::clamp(float(ph) / std::max(1.0f, density), 320.0f, 600.0f)
                               : device == MenuDevice::Controller ? 468.0f : 522.0f;
    const float min_width = touch ? 520.0f : device == MenuDevice::Controller ? 710.0f : 860.0f;
    const float k = std::max(target / float(ph), min_width / float(pw));
    const int w = int(std::lround(float(pw) * k)), h = int(std::lround(float(ph) * k));
    int old_w = 0, old_h = 0;
    SDL_RendererLogicalPresentation mode = SDL_LOGICAL_PRESENTATION_DISABLED;
    SDL_GetRenderLogicalPresentation(r_, &old_w, &old_h, &mode);
    if (old_w != w || old_h != h || mode != SDL_LOGICAL_PRESENTATION_LETTERBOX)
        SDL_SetRenderLogicalPresentation(r_, w, h, SDL_LOGICAL_PRESENTATION_LETTERBOX);
    const float sx = float(w) / float(ww), sy = float(h) / float(wh);
    float x0 = std::clamp(std::ceil(safe.x * sx), 0.0f, float(w) * 0.20f);
    float y0 = std::clamp(std::ceil(safe.y * sy), 0.0f, float(h) * 0.20f);
    float x1 = std::clamp(std::floor((safe.x + safe.w) * sx), float(w) * 0.80f, float(w));
    float y1 = std::clamp(std::floor((safe.y + safe.h) * sy), float(h) * 0.80f, float(h));
    // On an ultrawide screen keep related controls within one glance.
    // Center on the usable area, including on asymmetric displays.
    if (!touch) {
        const float margin = std::max(0.0f, std::floor((x1 - x0 - 1.89f * float(h)) * 0.5f));
        x0 += margin;
        x1 -= margin;
    }
    set_layout(float(w), float(h), {x0, y0, x1 - x0, y1 - y0}, touch);
    menu_device_ = device;
}

UiRect intersect(UiRect a, UiRect b) {
    const float x = std::max(a.x, b.x), y = std::max(a.y, b.y);
    return {x, y, std::max(0.0f, std::min(a.right(), b.right()) - x), std::max(0.0f, std::min(a.bottom(), b.bottom()) - y)};
}

UiRect inset(UiRect a, float dx, float dy) {
    return {a.x + dx, a.y + dy, std::max(0.0f, a.w - dx * 2), std::max(0.0f, a.h - dy * 2)};
}

bool menu_view_event(UiRect view, const SDL_Event& e) {
    switch (e.type) {
    case SDL_EVENT_FINGER_DOWN: return view.contains(e.tfinger.x, e.tfinger.y);
    case SDL_EVENT_MOUSE_BUTTON_DOWN: return view.contains(e.button.x, e.button.y);
    case SDL_EVENT_MOUSE_WHEEL: return view.contains(e.wheel.mouse_x, e.wheel.mouse_y);
    default: return true;
    }
}

MenuClip::MenuClip(Ui& ui, UiRect a) : renderer_(ui.renderer()), clipped_(SDL_RenderClipEnabled(renderer_)) {
    if (clipped_) {
        SDL_GetRenderClipRect(renderer_, &old_);
        a = intersect(a, {float(old_.x), float(old_.y), float(old_.w), float(old_.h)});
    }
    const SDL_Rect r{int(std::floor(a.x)), int(std::floor(a.y)), int(std::ceil(a.w)), int(std::ceil(a.h))};
    SDL_SetRenderClipRect(renderer_, &r);
}

MenuClip::~MenuClip() { SDL_SetRenderClipRect(renderer_, clipped_ ? &old_ : nullptr); }

void MenuScroll::layout(UiRect view, float content, float pitch) {
    pitch = std::max(1.0f, pitch);
    if (pitch != pitch_) {
        offset_ = (offset_ / pitch_) * pitch;
        stop();
    }
    view_ = view;
    pitch_ = pitch;
    content_ = content;
    offset_ = std::clamp(offset_, 0.0f, limit());
    // Even a short list owns a vertical drag until release (e.g. over a slider).
    if (limit() <= 0) velocity_ = 0;
}

void MenuScroll::tick(double dt) {
    const float step = float(std::clamp(dt, 0.0, 0.08));
    elapsed_ += float(std::max(dt, 0.0));
    if (dragging_ || velocity_ == 0) return;
    const float decay = std::exp(-5.6f * step);
    offset_ = std::clamp(offset_ + velocity_ * (1 - decay) / 5.6f, 0.0f, limit());
    velocity_ *= decay;
    if (offset_ <= 0 || offset_ >= limit() || std::abs(velocity_) < 12) velocity_ = 0;
}

void MenuScroll::page(int direction) {
    if (view_.h <= 0 || !direction) return;
    // The last page can overlap its neighbour. A step back should still
    // land on the previous page boundary, including after a partial drag.
    const float page = direction > 0 ? std::floor((offset_ + 0.001f) / view_.h) + 1
                                     : std::ceil((offset_ - 0.001f) / view_.h) - 1;
    jump(page * view_.h);
}

void MenuScroll::show(float top, float height) {
    jump(std::clamp(offset_, top + std::min(view_.h, height) - view_.h, top));
}

int MenuScroll::at(float x, float y) const {
    if (!view_.contains(x, y)) return -1;
    const float pos = y - view_.y + offset_;
    return pos >= 0 && pos < content_ ? int(pos / pitch_) : -1;
}

bool MenuScroll::input(const MenuAction& a) {
    using K = MenuAction::Kind;
    if (a.kind == K::Press) {
        const bool was_moving = velocity_ != 0 && view_.contains(a.x, a.y);
        stop();
        braking_ = was_moving;
        sample_ = a.timestamp;
        elapsed_ = 0;
        return was_moving;
    }
    if (a.kind == K::Click) {
        const bool consume = braking_ || (velocity_ != 0 && view_.contains(a.x, a.y));
        stop();
        return consume;
    }
    if (a.kind == K::Wheel && view_.contains(a.x, a.y)) {
        jump(offset_ - a.wheel * pitch_);
        return true;
    }
    // Event time keeps the release speed independent of the render rate.
    // Tests and scripted pointers without timestamps use the frame clock.
    const float interval = sample_ && a.timestamp >= sample_ ? float(a.timestamp - sample_) * 1e-9f : elapsed_;
    if (a.kind == K::DragEnd) {
        const bool consumed = dragging_ || braking_;
        if (interval > 0.08f || a.canceled || !a.finger || std::abs(velocity_) < 45) velocity_ = 0;
        dragging_ = braking_ = false;
        return consumed;
    }
    if (a.kind != K::Drag || (!dragging_ && !view_.contains(a.sx, a.sy))) return false;
    if (!dragging_) origin_ = offset_, velocity_ = 0, dragging_ = true;
    const float before = offset_;
    offset_ = std::clamp(origin_ - (a.y - a.sy), 0.0f, limit());
    const float speed = (offset_ - before) / std::max(1.0f / 120, interval);
    const float recent = interval > 0.08f ? speed : 0.35f * velocity_ + 0.65f * speed;
    velocity_ = a.finger ? std::clamp(recent, -3200.0f, 3200.0f) : 0;
    sample_ = a.timestamp;
    elapsed_ = 0;
    return true;
}

void MenuScroll::draw(Ui& ui, bool paper) const {
    if (limit() <= 0 || view_.h < 4) return;
    const MenuPalette& p = ui.palette();
    Color shade = paper ? p.paper : p.deep;
    for (int i = 0; i < 7; ++i) {
        shade.a = u8(126 - 18 * i);
        if (offset_ > 1) ui.fill(view_.x, view_.y + float(i), view_.w, 1, shade);
        if (offset_ + 1 < limit()) ui.fill(view_.x, view_.bottom() - 1 - float(i), view_.w, 1, shade);
    }
    const float x = view_.right() - 4, h = std::min(view_.h, std::max(18.0f, view_.h * view_.h / content_));
    const float y = view_.y + (view_.h - h) * offset_ / limit();
    ui.fill(x, view_.y, 3, view_.h, paper ? p.line : Color{172,202,236,35});
    ui.fill_round(x, y, 3, h, 1.5f, paper ? p.faint : p.muted);
}

int MenuList::update(const MenuInput& m, std::span<const MenuAction> actions, double dt, int count, int jump) {
    scroll_.tick(dt);
    if (count <= 0) {
        reset();
        return -1;
    }
    const int d = jump > 0 && m.pressed(PadButton::L1) ? -jump :
                  jump > 0 && m.pressed(PadButton::R1) ? jump : m.vertical();
    if (d) follow_ = true, hover_ = -1;
    selected = std::clamp(selected + d, 0, count - 1);
    for (const auto& a : actions) {
        using K = MenuAction::Kind;
        const int held = pressed_;
        hover_ = -1;
        if (a.kind != K::Hover) pressed_ = -1;
        if (scroll_.input(a)) continue;
        const int i = at(a.x, a.y);
        if (i < 0 || i >= count) continue;
        if (a.kind == K::Press) pressed_ = i;
        else if (a.kind == K::Hover) hover_ = i;
        else if (a.kind == K::Click && (held < 0 || i == held)) {
            selected = i;
            return i;
        }
    }
    return m.pressed(PadButton::Cross) ? selected : -1;
}

void MenuList::draw(Ui& ui, UiRect area, int count, const Paint& paint, bool paper, float pitch) {
    if (pitch <= 0) pitch = ui.row_height();
    scroll_.layout(area, pitch * float(count), pitch);
    selected = std::clamp(selected, 0, std::max(0, count - 1));
    if (std::exchange(follow_, false) || height_ != area.h) scroll_.show_row(selected);
    height_ = area.h;
    MenuClip clip(ui, area);
    ui.fill(area.x, area.y, area.w, area.h, paper ? ui.palette().paper : ui.palette().dark);
    for (int i = scroll_.first(); i < std::min(count, scroll_.end()); ++i)
        paint(i, scroll_.row(i), i == selected, i == pressed_ || i == hover_);
    scroll_.draw(ui, paper);
}

UiRect menu_body(const Ui& ui) {
    const UiRect s = ui.safe();
    return {s.x, s.y + ui.header_height(), s.w, std::max(0.0f, s.h - ui.header_height() - ui.footer_height())};
}

void menu_header(Ui& ui, std::string_view title, std::string_view hint, UiRect* back, std::string_view back_text, float end) {
    const MenuPalette& p = ui.palette();
    const UiRect s = ui.safe();
    const float h = ui.header_height();
    ui.gradient({0, 0, ui.width(), s.y + h}, p.chrome, p.deep);
    ui.fill(0, s.y + h - 1, ui.width(), 1, Color{204,213,245,42});
    float x = s.x + 14;
    if (back) {
        if (back_text.starts_with("< ")) back_text.remove_prefix(2);
        const float w = std::max(78.0f, Ui::measure(back_text, 16) + 40);
        *back = {s.x, s.y, w, h};
        ui.label({s.x + 9, s.y - 1, 17, h}, "<", 20, p.bright, 0.5f);
        ui.label({s.x + 28, s.y, w - 30, h}, back_text, 16, p.ink);
        ui.fill(back->right(), s.y + 10, 1, h - 20, Color{210,220,255,74});
        x = back->right() + 15;
    }
    const float right = (end ? end : s.right()) - 12;
    ui.label({x, s.y, right - x, h}, title, 21, p.ink, 0, FontFace::Title);
    x += Ui::measure(title, 21, FontFace::Title) + 16;
    if (right - x > 30) ui.label({x, s.y, right - x, h}, hint, 15, p.muted, 1);
}

float picker_pitch(const Ui& ui, float height) {
    const float minimum = ui.touch() ? 44.0f : 27.0f;
    return height / std::max(1.0f, std::floor(height / minimum));
}

float menu_path(Ui& ui, std::string_view parent, std::string_view page, std::string_view detail) {
    menu_header(ui, {}, {});
    const auto& p = ui.palette();
    const auto s = ui.safe();
    const float h = ui.header_height(), x = s.x + 14;
    const std::string prefix = std::string(parent) + "    /";
    const float w = Ui::measure(prefix, 16) + 14;
    const float info = std::min(s.w * 0.38f, Ui::measure(detail, 15) + 14);
    ui.label({x, s.y, w, h}, prefix, 16, p.muted);
    ui.label({x + w, s.y, s.w - w - info - 28, h}, page, 21, p.ink, 0, FontFace::Title);
    ui.label({s.right() - 14 - info, s.y, info, h}, detail, 15, p.muted, 1);
    return x + w + Ui::measure(page, 21, FontFace::Title);
}

void menu_button(Ui& ui, UiRect box, std::string_view label, bool active, bool primary) {
    const MenuPalette& p = ui.palette();
    const UiRect face = inset(box, 2, std::max(2.0f, (box.h - 34) / 2));
    if (active || primary) ui.selection(face);
    else {
        ui.fill(face.x, face.y, face.w, face.h, p.panel);
        ui.frame(face.x, face.y, face.w, face.h, Color{166,187,225,98});
    }
    ui.label(inset(face, 5), label, 16, p.ink, 0.5f);
}

namespace {
void field_label(Ui& ui, UiRect r, std::string_view text, Color color, float align = 0) {
    const float size = ui.touch() ? 16.5f : 16.0f;
    if (r.w <= 0 || text.empty()) return;
    if (r.h >= 42 && Ui::measure(text, size) > r.w) {
        const auto lines = Ui::wrap(text, r.w * Ui::kBodyEm / 15.0f);
        if (lines.size() >= 2) {
            const float half = r.h / 2;
            ui.label({r.x, r.y + 2, r.w, half}, lines[0], 15, color, align);
            ui.label({r.x, r.y + half - 2, r.w, half}, lines.size() > 2 ? lines[1] + "..." : lines[1], 15, color, align);
            return;
        }
    }
    ui.label(r, text, size, color, align);
}
} // namespace

void menu_row(Ui& ui, UiRect r, std::string_view label, std::string_view value, bool selected, bool paper, bool enabled, bool pressed) {
    const MenuPalette& p = ui.palette();
    if (selected || pressed) ui.selection(r, pressed);
    else ui.fill(r.x, r.bottom() - 1, r.w, 1, paper ? p.line : Color{189,205,244,43});
    const Color ink = selected || pressed ? p.ink : paper ? p.text : p.ink;
    const Color muted = selected || pressed ? p.ink : paper ? p.faint : p.muted;
    const float value_w = value.empty() ? 0 : std::min(r.w * 0.45f, Ui::measure(value, 15) + 14);
    field_label(ui, {r.x + 13, r.y, r.w - 24 - value_w, r.h}, label, enabled ? ink : muted);
    if (value_w > 0) ui.label({r.right() - 12 - value_w, r.y, value_w, r.h}, value, 15, muted, 1);
}

void menu_note(Ui& ui, UiRect r, std::string_view message, bool error) {
    if (message.empty()) return;
    const MenuPalette& p = ui.palette();
    ui.fill(r.x, r.y, r.w, r.h, p.panel);
    ui.label(inset(r, 12), message, 15, error ? Color{255,160,147} : p.ink);
}

void menu_footer(Ui& ui, std::string_view hint) {
    if (ui.touch()) return;
    const UiRect s = ui.safe();
    const float y = s.bottom() - ui.footer_height();
    ui.fill(0, y, ui.width(), ui.height() - y, ui.palette().deep);
    ui.fill(0, y, ui.width(), 1, Color{174,189,230,48});
    ui.label({s.x + 14, y, s.w - 28, ui.footer_height()}, hint, 14, ui.palette().muted);
}

int MenuSections::input(std::span<const MenuAction> actions, double dt) {
    scroll_.tick(dt);
    for (const auto& a : actions) {
        using K = MenuAction::Kind;
        if (a.kind != K::Hover) pressed_ = -1;
        if (scroll_.input(a)) continue;
        if (a.kind == K::Press) pressed_ = scroll_.at(a.x, a.y);
        if (a.kind == K::Click) {
            if (const int row = scroll_.at(a.x, a.y); row >= 0) return row;
        }
    }
    return -1;
}

int MenuSections::key_event(const SDL_Event& e, MenuInput& menu, bool nested) {
    if (e.type != SDL_EVENT_KEY_DOWN || e.key.repeat) return 0;
    const auto key = e.key.scancode;
    if (key == SDL_SCANCODE_ESCAPE && !focused && !nested) {
        focused = true;
        current_ = -1; // bring the current section back into view after scrolling
    } else if (key == SDL_SCANCODE_RIGHT && focused) {
        focused = false;
    } else if (key != SDL_SCANCODE_TAB) {
        return 0; // Escape in the section list follows the normal Back binding.
    }
    // One key, one action. Escape also maps to Back, Tab to Select (clear binding),
    // and holding Right would otherwise change the value we just returned to.
    menu.suppress();
    if (key == SDL_SCANCODE_TAB) return (e.key.mod & SDL_KMOD_SHIFT) ? -1 : 1;
    return 0;
}

UiRect MenuSections::draw(Ui& ui, UiRect body, std::span<const char* const> names, int current) {
    const float pitch = ui.touch() ? 46.0f : 36.0f;
    const float w = std::clamp(body.w * 0.245f, 124.0f, 235.0f);
    const UiRect view{body.x, body.y, w, body.h};
    scroll_.layout(view, pitch * float(names.size()), pitch);
    if (current_ != current || height_ != body.h) {
        current_ = current;
        height_ = body.h;
        scroll_.show_row(current);
    }
    MenuClip clip(ui, view);
    const auto& p = ui.palette();
    ui.fill(view.x, view.y, view.w, view.h, p.deep);
    for (int i = scroll_.first(); i < std::min(int(names.size()), scroll_.end()); ++i) {
        const UiRect r = scroll_.row(i);
        if (i == current && !focused && i != pressed_) {
            ui.fill(r.x, r.y, r.w, r.h, p.surface);
            ui.fill(r.x, r.y, 4, r.h, p.edge);
            ui.label(inset(r, 13), names[size_t(i)], 16, p.bright);
        } else {
            menu_row(ui, r, names[size_t(i)], {}, i == current, false, true, i == pressed_);
        }
    }
    scroll_.draw(ui);
    return {view.right(), view.y, body.w - w, view.h};
}

MenuField::Place MenuField::draw(Ui& ui, UiRect r, bool selected, bool pressed, int row, bool paper) const {
    Place hit{r, {}, {}, {}, {}, {}, row};
    auto p = ui.palette();
    if (!paper) {
        p.light = p.panel;
        p.text = p.ink;
        p.faint = p.muted;
        p.key = p.bright;
        p.danger = {255,157,151};
        p.line = {166,187,225,42};
    }
    if (style == Style::Heading) {
        ui.fill(r.x, r.y, r.w, r.h, p.light);
        ui.label(inset(r, 13), label, 16, p.key, 0, FontFace::Title);
        return hit;
    }
    const bool on = (selected || pressed) && enabled && style != Style::Fact;
    if (on) ui.selection(r, pressed);
    else if (selected && style != Style::Fact) ui.frame(r.x, r.y, r.w, r.h, p.faint);
    else ui.fill(r.x + 12, r.bottom() - 1, r.w - 18, 1, p.line);
    const Color dim = on ? p.ink : p.faint;
    const Color detail = !paper && !on ? Color{p.ink.r, p.ink.g, p.ink.b, 204} : dim;
    const Color ink = !enabled || style == Style::Fact ? dim : on ? p.ink : p.text;
    const Color accent = on ? p.ink : enabled ? p.key : p.faint;
    const float tap = ui.touch() ? 44.0f : 32.0f;
    float end = r.right() - 6;
    const auto slot = [&](UiRect& box, std::string_view glyph) {
        end -= tap;
        box = {end, r.y, tap, r.h};
        ui.fill(end, r.y + 5, 1, r.h - 10, on ? Color{255,255,255,90} : p.line);
        ui.label(box, glyph, 20, accent, 0.5f);
    };
    if (other && enabled) slot(hit.more, "...");
    if (steps && enabled) {
        slot(hit.forward, "+");
        slot(hit.back, "-");
    }
    const float start = r.x + 13;
    end -= 8;
    const float room = std::max(0.0f, end - start);
    const float key_space = std::min(room * 0.43f, Ui::measure(label, 16.5f) + 12);
    const float reserve = style == Style::Action && enabled && !steps ? 21.0f : 0.0f;
    float val = value.empty() ? 0.0f : std::min(std::max(0.0f, room - key_space - reserve), Ui::measure(value, 16.5f) + 10);
    if (style == Style::Slider && room > 195) {
        const float w = std::clamp(room * 0.29f, 58.0f, 160.0f);
        hit.track = {end - w, r.y, w, r.h};
        const float y = r.y + r.h / 2 - 1.5f;
        const float f = w * std::clamp(fraction, 0.0f, 1.0f);
        ui.fill(end - w, y, w, 3, on ? Color{255,255,255,90} : p.line);
        ui.fill(end - w, y, f, 3, accent);
        ui.fill_round(end - w + f - 4, y - 5, 8, 13, 3, accent);
        end -= w + 12;
        val = std::min(val, room * 0.29f);
    } else if (style == Style::Action && enabled && !steps) {
        ui.label({end - 14, r.y, 14, r.h}, ">", 17, accent, 1);
        end -= 21;
    } else if (style == Style::Choice && enabled && !steps) {
        const float cy = r.y + r.h / 2;
        for (int i = 0; i < 4; ++i) ui.fill(end - 10 + float(i), cy - 1 + float(i), 9 - 2 * float(i), 1, accent);
        end -= 15;
        val = std::max(val, std::min(90.0f, room / 3));
    } else if (style == Style::Switch) {
        const float y = r.y + r.h / 2 - 9;
        ui.fill_round(end - 36, y, 36, 18, 9, fraction > 0 ? (on ? p.edge : p.primary) : p.faint);
        ui.fill_round(end - 34 + (fraction > 0 ? 18 : 0), y + 2, 14, 14, 7, on && fraction > 0 ? p.dark : p.ink);
        end -= 43;
    }
    hit.value = {end - val, r.y, val, r.h};
    const float space = std::max(0.0f, end - val - start - 6);
    const float badge = tag.empty() ? 0 : std::min(space * 0.4f, Ui::measure(tag, 13) + 12);
    field_label(ui, {start, r.y, space - badge, r.h}, label, ink);
    if (badge > 0) ui.label({start + space - badge, r.y, badge, r.h}, tag, 13, accent, 1);
    const Color normal = style == Style::Action ? detail : accent;
    field_label(ui, hit.value, value, bad ? (on ? p.edge : p.danger) : value_color.value_or(normal), 1);
    return hit;
}

const MenuFields::Place* MenuFields::at(float x, float y, const MenuScroll& scroll, int pinned) const {
    for (const auto& p : places)
        if ((p.row == pinned || scroll.view().contains(x, y)) && p.r.contains(x, y)) return &p;
    return nullptr;
}

MenuFields::Hit MenuFields::input(const MenuAction& a, MenuScroll& scroll, int pinned) {
    using K = MenuAction::Kind;
    const int held = held_;
    if (a.kind != K::Hover) held_ = -1;
    if (a.kind == K::Press || a.kind == K::DragEnd) dragging_ = -1;
    const auto slider = [&](const Place& p) {
        return Hit{Kind::Slide, p.row, std::clamp((a.x - p.track.x) / p.track.w, 0.0f, 1.0f)};
    };
    if (a.kind == K::Drag && !scroll.dragging()) {
        if (dragging_ < 0 && std::abs(a.x - a.sx) > std::abs(a.y - a.sy)) {
            const auto* p = at(a.sx, a.sy, scroll, pinned);
            if (p && p->track.contains(a.sx, a.sy)) dragging_ = p->row;
        }
        if (dragging_ >= 0) {
            for (const auto& p : places)
                if (p.row == dragging_ && p.track.w > 0) return slider(p);
            return {};
        }
    }
    if (scroll.input(a) || (a.kind != K::Hover && a.kind != K::Press && a.kind != K::Click)) return {};
    const auto* p = at(a.x, a.y, scroll, pinned);
    if (!p) return {};
    if (a.kind == K::Press) {
        held_ = p->row;
        return {};
    }
    if (a.kind == K::Hover) return {Kind::Hover, p->row};
    if (held >= 0 && held != p->row) return {};
    if (p->more.contains(a.x, a.y)) return {Kind::Options, p->row};
    if (p->back.contains(a.x, a.y)) return {Kind::Less, p->row};
    if (p->forward.contains(a.x, a.y)) return {Kind::More, p->row};
    if (p->track.contains(a.x, a.y)) return slider(*p);
    return {Kind::Activate, p->row, 0, p->value.contains(a.x, a.y)};
}

UiRect menu_message(Ui& ui, UiRect body, std::string_view message, bool error, int lines) {
    if (message.empty()) return body;
    const auto text = Ui::wrap(message, std::max(10.0f, body.w - 28) * Ui::kBodyEm / 15);
    const int n = std::min(int(text.size()), lines);
    const float h = std::min(body.h, 10 + 18.0f * float(n));
    body.h -= h;
    ui.fill(body.x, body.bottom(), body.w, h, ui.palette().panel);
    for (int i = 0; i < n; ++i)
        ui.label({body.x + 12, body.bottom() + 5 + 18 * float(i), body.w - 24, 18}, text[size_t(i)], 15,
                 error ? Color{255,164,154} : ui.palette().ink);
    return body;
}

void menu_dialog(Ui& ui, std::string_view title, std::span<const std::string> lines,
                 std::string_view no, std::string_view yes, bool affirmative, UiRect& cancel, UiRect& accept, MenuScroll* scroll) {
    const MenuPalette& p = ui.palette();
    const UiRect s = ui.safe();
    const float w = std::min(490.0f, s.w - 24), pitch = 19;
    std::vector<std::string> text;
    for (const auto& line : lines) {
        const auto words = Ui::wrap(line, (w - 32) * Ui::kBodyEm / 16);
        text.insert(text.end(), words.begin(), words.end());
    }
    const float h = std::min(s.h - 12, 116 + pitch * float(text.size()));
    const float x = s.x + (s.w - w) / 2, y = s.y + (s.h - h) / 2;
    ui.fill(0, 0, ui.width(), ui.height(), Color{0,0,0,172});
    ui.fill(x, y, w, h, p.dark);
    ui.gradient({x, y, w, 44}, p.chrome, p.panel);
    ui.label({x + 14, y, w - 28, 44}, title, 20, p.ink, 0, FontFace::Title);
    {
        const UiRect view{x + 4, y + 52, w - 8, h - 106};
        MenuClip clip(ui, view);
        if (scroll) scroll->layout(view, float(text.size()) * pitch, pitch);
        float top = view.y - (scroll ? scroll->offset() : 0);
        for (const auto& line : text) {
            ui.label({x + 16, top, w - 32, pitch}, line, 16, p.ink);
            top += pitch;
        }
        if (scroll) scroll->draw(ui);
    }
    cancel = {x + 10, y + h - 54, (w - 28) / 2, 48};
    accept = {cancel.right() + 8, cancel.y, cancel.w, cancel.h};
    menu_button(ui, cancel, no, !affirmative);
    menu_button(ui, accept, yes, affirmative);
}

void menu_update_prompt(Ui& ui, std::string_view title, std::string_view body, bool notes, int ok,
                        int focus, std::span<UiRect, 3> targets) {
    const UiRect safe = ui.safe();
    const auto& p = ui.palette();
    const float w = std::min(510.0f, safe.w - 24);
    const auto lines = Ui::wrap(body, (w - 32) * Ui::kBodyEm / 16);
    const float pitch = ui.touch() ? 48.0f : 40.0f;
    const float h = std::min(safe.h - 8, 74 + 19 * float(lines.size()) + pitch * (notes ? 2 : 1));
    const UiRect box{safe.x + (safe.w - w) / 2, safe.y + (safe.h - h) / 2, w, h};
    ui.fill(0, 0, ui.width(), ui.height(), Color{0, 0, 0, 172});
    ui.fill(box.x, box.y, w, h, p.dark);
    ui.gradient({box.x, box.y, w, 44}, p.chrome, p.panel);
    ui.label({box.x + 14, box.y, w - 28, 44}, title, 20, p.ink, 0, FontFace::Title);
    float y = box.bottom() - 6 - pitch * (notes ? 2 : 1);
    const float step = std::min(19.0f, (y - box.y - 50) / float(std::max<size_t>(1, lines.size())));
    for (size_t i = 0; i < lines.size(); ++i)
        ui.label({box.x + 16, box.y + 48 + float(i) * step, w - 32, step}, lines[i], std::min(16.0f, step), p.ink);
    if (ok >= 0) {
        targets[size_t(ok)] = {box.x + 8, y, w - 16, pitch};
        menu_button(ui, targets[size_t(ok)], "OK", true);
    } else {
        targets[0] = {box.x + 8, y, w / 2 - 8, pitch};
        targets[1] = {box.x + w / 2, y, w / 2 - 8, pitch};
        menu_button(ui, targets[0], "Download update", focus == 0);
        menu_button(ui, targets[1], "Later", focus == 1);
    }
    if (notes) {
        targets[2] = {box.x + 8, y + pitch, w - 16, pitch};
        menu_button(ui, targets[2], "Release notes", focus == 2);
    }
}

void MenuChoices::open(std::string heading, std::vector<std::string> options, int selected) {
    heading_ = std::move(heading);
    options_ = std::move(options);
    selected_ = std::clamp(selected, 0, std::max(0, int(options_.size()) - 1));
    scroll_ = {};
    box_ = back_ = {};
    follow_ = true;
}

int MenuChoices::update(const MenuInput& m, std::span<const MenuAction> actions, double dt) {
    if (!active()) return -1;
    scroll_.tick(dt);
    if (const int v = m.vertical()) {
        selected_ = std::clamp(selected_ + v, 0, int(options_.size()) - 1);
        follow_ = true;
    }
    int result = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle) ? -1 :
                 m.pressed(PadButton::Cross) ? selected_ : -2;
    for (const MenuAction& a : actions) {
        if (scroll_.input(a)) continue;
        if (a.kind == MenuAction::Kind::Back) result = -1;
        const bool click = a.kind == MenuAction::Kind::Click;
        if (click && (back_.contains(a.x, a.y) || !box_.contains(a.x, a.y))) result = -1;
        if (click || a.kind == MenuAction::Kind::Hover) {
            const int row = scroll_.at(a.x, a.y);
            if (row >= 0 && row < int(options_.size())) {
                selected_ = row;
                if (click) result = row;
            }
        }
        if (result != -2) break;
    }
    if (result != -2) close();
    return result;
}

void MenuChoices::draw(Ui& ui, std::span<const Color> chips) {
    if (!active()) return;
    const MenuPalette& p = ui.palette();
    const UiRect s = ui.safe();
    const float row = ui.touch() ? 46.0f : 34.0f, cap = 48;
    const float w = std::min(410.0f, s.w - 20), content = row * float(options_.size()), h = std::min(s.h - 20, content + cap);
    box_ = {s.x + (s.w - w) / 2, s.y + (s.h - h) / 2, w, h};
    ui.fill(0, 0, ui.width(), ui.height(), Color{0,0,0,152});
    ui.fill(box_.x, box_.y, w, h, p.dark);
    ui.gradient({box_.x, box_.y, w, cap}, p.chrome, p.panel);
    ui.label({box_.x + 14, box_.y, w - 112, cap}, heading_, 20, p.ink, 0, FontFace::Title);
    back_ = {box_.right() - 90, box_.y, 86, cap};
    menu_button(ui, back_, "Cancel");
    const UiRect area{box_.x, box_.y + cap, w, h - cap};
    scroll_.layout(area, content, row);
    if (std::exchange(follow_, false)) scroll_.show_row(selected_);
    MenuClip clip(ui, area);
    for (int i = scroll_.first(); i < std::min(int(options_.size()), scroll_.end()); ++i) {
        UiRect r = scroll_.row(i);
        if (i < int(chips.size())) {
            const float y = r.y + r.h / 2 - 9;
            ui.fill(r.x + 12, y, 24, 18, chips[size_t(i)]);
            ui.frame(r.x + 12, y, 24, 18, p.muted);
            r.x += 40, r.w -= 40;
        }
        menu_row(ui, r, options_[size_t(i)], {}, selected_ == i);
    }
    scroll_.draw(ui);
}

} // namespace gt3r
