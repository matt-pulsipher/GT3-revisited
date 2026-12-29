#include "app/launcher.h"

#include <numbers>

namespace gt3r {

// Small line icons on a 20-unit grid. Drawn at the current UI scale, with
// the same stroke and foreground color as the adjacent label.
void menu_icon(Ui& ui, MenuIcon icon, float x, float y, float size, Color color) {
    const float s = size / 20;
    const SDL_FColor c{color.r / 255.f, color.g / 255.f, color.b / 255.f, color.a / 255.f};
    auto line = [&](float ax, float ay, float bx, float by) {
        const float k = 0.8f / std::max(0.01f, std::hypot(by - ay, bx - ax));
        const float dx = (by - ay) * k, dy = (ax - bx) * k;
        auto v = [&](float a, float b) -> SDL_Vertex { return {{x + a*s, y + b*s}, c, {}}; };
        const SDL_Vertex vs[] = {v(ax+dx, ay+dy), v(bx+dx, by+dy), v(bx-dx, by-dy), v(ax-dx, ay-dy)};
        constexpr int idx[]{0,1,2,2,3,0};
        SDL_RenderGeometry(ui.renderer(), nullptr, vs, 4, idx, 6);
    };
    auto path = [&](std::initializer_list<SDL_FPoint> points) {
        auto a = points.begin();
        for (auto b = a + 1; b != points.end(); ++b, ++a) line(a->x, a->y, b->x, b->y);
    };
    auto ring = [&](float cx, float cy, float r) {
        constexpr float step = std::numbers::pi_v<float> / 10;
        for (int i = 0; i < 20; ++i) {
            const float a = float(i) * step;
            line(cx + r*std::cos(a), cy + r*std::sin(a), cx + r*std::cos(a+step), cy + r*std::sin(a+step));
        }
    };
    switch (icon) {
    case MenuIcon::Play: {
        const SDL_Vertex vs[] = {{{x + 4*s, y + 2*s},c,{}}, {{x + 18*s, y + 10*s},c,{}}, {{x + 4*s, y + 18*s},c,{}}};
        SDL_RenderGeometry(ui.renderer(), nullptr, vs, 3, nullptr, 0);
        break;
    }
    case MenuIcon::Resume:
        ring(10,10,8);
        path({{1,3},{1,9},{7,9}});
        path({{10,5},{10,10},{14,13}});
        break;
    case MenuIcon::Flag:
        path({{3,19},{3,3},{8,2},{13,4},{18,3},{18,12},{13,13},{8,11},{3,12}});
        break;
    case MenuIcon::Trophy:
        path({{5,2},{15,2},{15,6},{14,10},{12,12},{10,13},{8,12},{6,10},{5,6},{5,2}});
        path({{5,4},{1,4},{2,8},{4,10},{6,10}});
        path({{15,4},{19,4},{18,8},{16,10},{14,10}});
        line(10,13,10,18); line(5,18,15,18);
        break;
    case MenuIcon::Timer:
        ring(10,12,7);
        line(7,1,13,1); line(10,1,10,5); line(15,7,18,4); line(10,12,13,9);
        break;
    case MenuIcon::Network:
        for (int i = 0; i < 4; ++i) {
            const float a = float(i);
            ui.fill(x+(2+4.5f*a)*s, y+(14-4*a)*s, 2.4f*s, (4+4*a)*s, color);
        }
        break;
    case MenuIcon::Edit:
        path({{2,18},{3,13},{14,2},{18,6},{7,17},{2,18}}); line(11,5,15,9); line(10,18,19,18);
        break;
    case MenuIcon::Car:
        path({{1,15},{1,10},{4,8},{6,4},{14,4},{16,8},{19,10},{19,15},{1,15}});
        line(4,8,16,8); line(3,12,6,12); line(14,12,17,12); line(3,15,3,18); line(17,15,17,18);
        break;
    case MenuIcon::Bike:
        ring(4,14,3.3f); ring(16,14,3.3f);
        path({{4,14},{7,8},{12,8},{16,14},{12,4},{9,4}});
        path({{3,7},{7,8},{10,14},{4,14}});
        break;
    case MenuIcon::Settings:
        for (float h : {4.f,10.f,16.f}) {
            const float cx = h == 10 ? 13 : 7;
            line(1,h,cx-2,h); ring(cx,h,2); line(cx+2,h,19,h);
        }
        break;
    case MenuIcon::Controls:
        path({{1,15},{3,6},{5,4},{15,4},{17,6},{19,15},{17,17},{13,13},{7,13},{3,17},{1,15}});
        line(4,8.5f,9,8.5f); line(6.5f,6,6.5f,11); line(12,10,13.5f,10); line(14.5f,7,16,7);
        break;
    case MenuIcon::Mods:
        path({{2,5},{10,1},{18,5},{18,15},{10,19},{2,15},{2,5},{10,9},{18,5}});
        line(10,9,10,19); line(6,3,14,7);
        break;
    case MenuIcon::Save:
        path({{2,2},{14,2},{18,6},{18,18},{2,18},{2,2}});
        path({{6,2},{6,7},{13,7},{13,2}}); path({{6,18},{6,11},{14,11},{14,18}});
        break;
    case MenuIcon::Music:
        path({{7,15},{7,5},{17,2},{17,13}}); ring(4.5f,15,2.5f); ring(14.5f,13,2.5f);
        break;
    case MenuIcon::Tools:
        path({{13,1},{9,3},{8,6},{9,9},{2,16},{4,18},{11,11},{15,11},{18,8},{18,5},{15,8},{11,5},{14,2}});
        break;
    case MenuIcon::Disc: ring(10,10,8); ring(10,10,2); line(6,9,9,6); break;
    case MenuIcon::Files:
        path({{1,17},{1,4},{8,4},{10,6},{19,6},{19,17},{1,17}}); line(1,9,19,9);
        break;
    }
}

std::vector<int> Launcher::column(int which) const {
    std::vector<int> keys;
    if (which == 2) {
        if (developer) keys.push_back(kBack);
        if (!badge.empty()) keys.push_back(kUpdates);
        if (!developer && !disc.empty()) keys.push_back(kDisc);
        if (quit) keys.push_back(kQuit);
    } else {
        for (const auto& i : items) if (i.column == which) keys.push_back(i.key);
    }
    return keys;
}

int Launcher::update(const MenuInput& menu, std::span<const MenuAction> pointer, double dt) {
    if (question_.active()) return question_.update(menu, pointer, dt) == 1 ? kQuit : kNone;
    scroll_.tick(dt);
    const std::vector<int> cols[]{column(0), column(1), column(2)};
    if (items.empty()) return kNone;
    int col = -1, row = 0;
    for (int i = 0; i < 3; ++i) {
        const auto it = std::find(cols[i].begin(), cols[i].end(), focus_);
        if (it != cols[i].end()) col = i, row = int(it - cols[i].begin());
    }
    if (col < 0) focus_ = items.front().key, col = items.front().column;
    if (const int v = menu.vertical()) {
        if (col == 2) {
            if (v > 0) col = 0, row = 0;
        } else if (v < 0 && row == 0 && !cols[2].empty()) {
            col = 2;
        } else row = std::clamp(row + v, 0, int(cols[col].size()) - 1);
        follow_ = true;
    }
    if (const int h = menu.horizontal()) {
        if (col == 2) row = std::clamp(row + h, 0, int(cols[2].size()) - 1);
        else if (!cols[1-col].empty()) col = 1-col, row = std::min(row, int(cols[col].size()) - 1);
        follow_ = true;
    }
    if (!cols[col].empty()) focus_ = cols[col][size_t(row)];
    int result = menu.pressed(PadButton::Cross) ? focus_ : kNone;
    if (menu.pressed(PadButton::Triangle)) result = developer ? kBack : quit ? kQuit : kNone;
    for (const auto& a : pointer) {
        using K = MenuAction::Kind;
        if (a.kind == K::Back && developer) return kBack;
        if (scroll_.input(a) || a.kind == K::DragEnd) {
            pressed_ = kNone;
            continue;
        }
        const HitArea* hit = hits_.at(a.x, a.y);
        if (a.kind == K::Press) pressed_ = hit ? hit->id : kNone;
        if (hit && a.kind == K::Hover) focus_ = hit->id;
        if (a.kind == K::Click) {
            if (hit && (pressed_ == kNone || pressed_ == hit->id)) result = focus_ = hit->id;
            pressed_ = kNone;
            break;
        }
    }
    if (result == kQuit) {
        question_.open("Quit Revisited?", {"Keep playing", "Quit"});
        return kNone;
    }
    if (result != kNone) cancel();
    return result;
}

void Launcher::render(Ui& ui) {
    const auto& p = ui.palette();
    const UiRect s = ui.safe();
    const float edge = std::round(0.042f * s.w);
    const int count = std::max(1, int(std::max(column(0).size(), column(1).size())));
    const bool tight = ui.touch() && s.h < 44.f * float(count) + 104;
    const float cap = tight ? 46.0f : std::clamp(s.h * 0.14f, 48.0f, 73.0f);
    const float gap = std::round(0.048f * s.w);
    const float w = std::floor((s.w - edge * 2 - gap) / 2);
    const float em = std::clamp(s.w * 0.0245f, 17.0f, 23.0f);
    const Color rule{179,207,255,45};
    ui.gradient({0, 0, ui.width(), ui.height()}, p.deep, p.surface);
    ui.gradient({0, 0, ui.width(), s.y + cap}, p.chrome, p.deep);
    ui.fill(0, s.y + cap - 1, ui.width(), 1, rule);
    hits_.clear();
    const int highlight = pressed_ == kNone ? focus_ : pressed_;
    auto header = [&](UiRect box, int key) {
        if (key == highlight) ui.selection(box, key == pressed_);
        hits_.add(box, key);
    };
    const auto title = ui.title() == MenuTitle::GT3 ? "GT3" : ui.title() == MenuTitle::TT ? "TT" : "GT4";
    float x = s.x + edge, right = s.right() - std::max(2.0f, edge - 12);
    if (developer) {
        const UiRect back{s.x, s.y, 88, cap};
        header(back, kBack);
        ui.label(back, "<  Back", 17, p.ink, 0.5f);
        ui.fill(back.right(), s.y + 11, 1, cap - 22, rule);
        ui.label({back.right() + 16, s.y, s.w - 210, cap}, "Developer tools", 25, p.ink, 0, FontFace::Title);
        ui.label({s.right() - 120, s.y, 96, cap}, version, 15, p.muted, 1);
    } else {
        const float name = std::clamp(0.033f * s.w, 22.0f, 32.0f);
        const float name_w = Ui::measure(title, name, FontFace::Title);
        ui.label({x, s.y, name_w + 2, cap}, title, name, p.ink, 0, FontFace::Title);
        x += name_w + 5;
        const float suffix = Ui::measure("Revisited", name);
        ui.label({x, s.y, suffix + 2, cap}, "Revisited", name, p.bright);
        x += suffix + 12;
        if (quit) {
            right -= 62;
            UiRect r{right, s.y, 62, cap};
            header(r, kQuit);
            ui.fill(right, s.y + cap * .25f, 1, cap * .50f, rule);
            ui.label(r, "Quit", 16, highlight == kQuit ? p.ink : p.muted, .5f);
        }
        if (!badge.empty()) {
            const float bw = std::min((right - x) * .36f, Ui::measure(badge, 15) + 24);
            header({x, s.y, bw, cap}, kUpdates);
            ui.label({x, s.y, bw, cap}, badge, 15, p.bright, .5f);
            x += bw + 8;
        }
        if (!disc.empty()) {
            const float rel = Ui::measure(release, 14);
            const float ww = std::min(right - x, Ui::measure(disc, 16) + rel + 82);
            const UiRect r{right - ww, s.y, ww, cap};
            header(r, kDisc);
            menu_icon(ui, MenuIcon::Disc, r.x + 9, r.y + (r.h - 18) / 2, 18, p.muted);
            const Color detail = highlight == kDisc ? p.ink : p.muted;
            if (!release.empty() && ww - rel - 78 < Ui::measure(disc, 16)) {
                const float half = cap / 2;
                ui.label({r.x + 36, r.y + 2, ww - 66, half}, disc, 16, p.ink);
                ui.label({r.x + 36, r.y + half - 2, ww - 66, half}, release, 14, detail);
            } else {
                ui.label({r.x + 36, r.y, ww - 66 - (release.empty() ? 0 : rel + 12), cap}, disc, 16, p.ink);
                ui.label({right - rel - 30, r.y, rel + 2, cap}, release, 14, detail, 1);
            }
            const float cy = s.y + cap / 2;
            for (int i = 0; i < 5; ++i) {
                ui.fill(right - 21 + float(i), cy - 2 + float(i), 2, 2, p.ink);
                ui.fill(right - 13 - float(i), cy - 2 + float(i), 2, 2, p.ink);
            }
        }
    }
    float top = s.y + cap;
    if (!notice.empty()) {
        const auto lines = Ui::wrap(notice, (s.w - edge * 2) * Ui::kBodyEm / 15);
        for (const auto& line : lines) {
            ui.label({s.x + edge, top, s.w - edge * 2, 20}, line, 15, Color{255,171,147});
            top += 20;
            if (top >= s.bottom() - 160) break;
        }
    }
    const UiRect view{s.x, top, s.w, std::max(48.f, s.bottom() - ui.footer_height() - top)};
    const float section = tight ? 24.0f : std::clamp(s.h * .086f, 24.0f, 46.0f);
    const float pitch = std::max(ui.touch() ? 44.0f : 34.0f, std::floor(std::min(s.h * .12f, (view.h - section - 12) / float(count))));
    const float content = section + float(count) * pitch;
    const float margin = std::max(0.0f, (view.h - content) * .40f);
    if (scroll_.view().h != view.h) follow_ = true;
    scroll_.layout(view, content > view.h ? content + 6 : content, pitch);
    if (focus_ == kNone && !items.empty()) focus_ = items.front().key;
    if (std::exchange(follow_, false)) {
        int n[2]{};
        for (const auto& i : items) {
            const int idx = n[i.column]++;
            if (i.key == focus_) scroll_.show(idx ? section + float(idx) * pitch : 0, idx ? pitch : section + pitch);
        }
    }
    {
        MenuClip clip(ui, view);
        const float y = view.y + margin - scroll_.offset();
        for (int col = 0; col < 2; ++col) {
            const float l = s.x + edge + float(col) * (w + gap);
            if (column(col).empty()) continue;
            ui.label({l, y, w, section}, developer ? (col ? "TOOLS" : "VIEWERS") : (col ? "SETUP & TOOLS" : "GAME"),
                     15, p.bright, 0, FontFace::Title);
            ui.fill(l, y + section - 1, w, 1, Color{p.bright.r,p.bright.g,p.bright.b,108});
            int idx = 0;
            for (const auto& i : items) {
                if (i.column != col) continue;
                const UiRect row{l, y + section + float(idx++) * pitch, w, pitch};
                if (row.bottom() <= view.y || row.y >= view.bottom()) continue;
                hits_.add(intersect(row, view), i.key);
                const bool on = i.key == highlight;
                if (on) ui.selection(row, i.key == pressed_);
                else ui.fill(row.x, row.bottom() - 1, row.w, 1, rule);
                const float icon = std::min(22.0f, em);
                menu_icon(ui, i.icon, l + 13, row.y + (pitch - icon) / 2, icon, on ? p.ink : p.muted);
                const float tx = l + icon + 25, maxw = row.right() - 12 - tx;
                const float name_w = std::min(maxw, Ui::measure(i.name, em) + 2);
                ui.label({tx, row.y, name_w, pitch}, i.name, em, p.ink);
                if (maxw - name_w > 25)
                    ui.label({tx + name_w + 6, row.y, maxw - name_w - 6, pitch}, i.note,
                             std::clamp(.019f * s.w, 14.0f, 17.0f), on ? p.ink : p.muted, 1);
            }
        }
        scroll_.draw(ui);
    }
    std::string hint = "{Arrows}  Select     {Cross}  Open";
    if (developer || quit) hint += developer ? "     {Triangle}  Back" : "     {Triangle}  Quit";
    menu_footer(ui, hint);
    if (!ui.touch() && !developer)
        ui.label({s.right() - 156, s.bottom() - ui.footer_height(), 140, ui.footer_height()}, version, 14, p.muted, 1);
    question_.draw(ui);
}

int DiscChooser::update(const MenuInput& m, std::span<const MenuAction> actions, double dt) {
    if (can_quit && m.pressed(PadButton::Triangle)) return kQuit;
    std::vector<int> keys;
    if (!badge.empty()) keys.push_back(kUpdates);
    keys.push_back(kBrowse);
    if (settings) keys.push_back(kSettings);
    if (can_quit) keys.push_back(kQuit);
    if (focus_ == 0 && discs.empty()) focus_ = kBrowse;
    if (focus_ != 0 && std::find(keys.begin(), keys.end(), focus_) == keys.end()) focus_ = kBrowse;
    if (m.horizontal() && !discs.empty()) focus_ = m.horizontal() > 0 ? 0 : kBrowse;
    if (focus_ != 0 && m.vertical()) {
        const int n = int(keys.size()), at = int(std::find(keys.begin(), keys.end(), focus_) - keys.begin());
        focus_ = keys[size_t((at + m.vertical() + n) % n)];
    }
    for (const auto& a : actions) {
        using K = MenuAction::Kind;
        const auto* h = hits_.at(a.x, a.y);
        if (a.kind == K::Hover && (h || list_.at(a.x, a.y) >= 0)) focus_ = h ? h->id : 0;
        if (a.kind == K::Press) pressed_ = h ? h->id : list_.at(a.x, a.y) >= 0 ? 0 : kNone;
        if (a.kind == K::Drag || a.kind == K::DragEnd || a.kind == K::Click) pressed_ = kNone;
        if (h && a.kind == K::Click) return h->id;
    }
    const int i = list_.update(focus_ == 0 ? m : MenuInput{}, actions, dt, int(discs.size()));
    if (i >= 0) return i;
    if (m.pressed(PadButton::Start) || m.pressed(PadButton::Cross)) return focus_ == 0 ? list_.selected : focus_;
    return kNone;
}

void DiscChooser::render(Ui& ui) {
    hits_.clear();
    const auto& p = ui.palette();
    const auto s = ui.safe();
    const int highlight = pressed_ == kNone ? focus_ : pressed_;
    float end = s.right();
    if (!badge.empty()) end -= std::max(96.0f, Ui::measure(badge, 16) + 24);
    menu_header(ui, title, version, nullptr, {}, end);
    if (!badge.empty()) {
        const UiRect button{end, s.y, s.right() - end - 6, ui.header_height()};
        hits_.add(button, kUpdates);
        menu_button(ui, button, badge, highlight == kUpdates);
    }
    const auto body = menu_message(ui, menu_body(ui), error, true);
    const float split = std::floor(body.w * 0.43f);
    const float margin = std::clamp(body.w * 0.033f, 12.0f, 36.0f);
    const float pitch = ui.touch() ? 48.0f : 40.0f;
    const float rows = float(1 + int(settings) + int(can_quit));
    float y = body.y + std::clamp((body.h - pitch * rows - 54) / 2, 1.0f, 46.0f);
    const float x = body.x + margin, w = split - 2 * margin;
    ui.label({x, y, w, 32}, game, 22, p.ink, 0, FontFace::Title);
    y += 44;
    const auto action = [&](int key, std::string_view name, MenuIcon icon) {
        const UiRect r{x - 6, y, w + 12, pitch};
        hits_.add(r, key);
        const bool selected = key == highlight;
        if (selected) ui.selection(r, pressed_ == key);
        else ui.fill(r.x, r.bottom() - 1, r.w, 1, Color{187,204,246,64});
        menu_icon(ui, icon, r.x + 13, r.y + (pitch - 18) / 2, 18, selected ? p.ink : p.muted);
        ui.label({r.x + 41, r.y, r.w - 48, pitch}, name, 17, p.ink);
        y += pitch;
    };
    action(kBrowse, "Open disc image", MenuIcon::Disc);
    if (settings) action(kSettings, "Settings", MenuIcon::Settings);
    if (can_quit) action(kQuit, "Quit", MenuIcon::Tools);
    UiRect area{body.x + split, body.y, body.w - split, body.h};
    ui.fill(area.x, area.y, area.w, area.h, p.paper);
    if (discs.empty()) {
        const float left = area.x + margin, room = area.w - 2 * margin;
        float top = area.y + std::min(48.0f, area.h * 0.15f);
        ui.label({left, top, room, 30}, "Disc library", 21, p.key, 0, FontFace::Title);
        top += 42;
        const std::string help = ui.touch() ? "Choose an ISO or CHD from your own disc." :
                                               "Open an ISO or CHD from your own disc, or drop the file here.";
        for (const auto& line : Ui::wrap(help + " Keep the file available while you play.", room * Ui::kBodyEm / 16)) {
            ui.label({left, top, room, 20}, line, 16, p.text);
            top += 20;
        }
    } else {
        ui.fill(area.x, area.y, area.w, 36, p.light);
        ui.label({area.x + 14, area.y, area.w - 28, 36}, "Recent discs", 16, p.key, 0, FontFace::Title);
        area.y += 36;
        area.h -= 36;
        list_.draw(ui, area, int(discs.size()), [&](int i, UiRect r, bool selected, bool pressed) {
            const auto& item = discs[size_t(i)];
            const bool on = (pressed_ == kNone && focus_ == 0 && selected) || pressed;
            if (on) ui.selection(r, pressed);
            else ui.fill(r.x + 12, r.bottom() - 1, r.w - 24, 1, p.line);
            const float left = r.x + 14, room = r.w - 30;
            ui.label({left, r.y + 3, room, r.h / 2}, item.name, 16, on ? p.ink : p.text);
            ui.label({left, r.y + r.h / 2 - 2, room, r.h / 2}, item.release.empty() ? item.path : item.release,
                     14, on ? p.ink : p.faint);
        }, true, ui.touch() ? 53.0f : 46.0f);
    }
    ui.footer(can_quit ? "{Arrows} Select    {Cross} Open    {Triangle} Quit" : "{Arrows} Select    {Cross} Open");
}

void resume_prompt(Ui& ui, std::span<const std::string> details, std::string_view warning, bool error,
                   std::string_view proceed, int selected, HitList& hits) {
    const auto& p = ui.palette();
    const auto s = ui.safe();
    const float w = std::min(486.0f, s.w - 16), x = s.x + (s.w - w) / 2;
    const auto lines = Ui::wrap(warning, (w - 28) * Ui::kBodyEm / 16);
    const float h = std::min(s.h - 8, 112.0f + float(details.size() + lines.size()) * 20);
    const float y = s.y + (s.h - h) / 2;
    ui.fill(0, 0, ui.width(), ui.height(), Color{0,0,0,175});
    ui.fill(x, y, w, h, p.dark);
    ui.gradient({x, y, w, 39}, p.chrome, p.panel);
    ui.label({x + 14, y, w - 28, 39}, "Suspended race", 20, p.ink, 0, FontFace::Title);
    UiRect line{x + 14, y + 44, w - 28, 20};
    for (const auto& detail : details) {
        ui.label(line, detail, 16, p.ink);
        line.y += 20;
    }
    line.y += 6;
    for (const auto& msg : lines) {
        if (line.bottom() > y + h - 52) break;
        ui.label(line, msg, 16, error ? Color{255,155,155} : p.muted);
        line.y += 20;
    }
    hits.clear();
    const float bw = (w - 22) / 3;
    const std::string_view labels[] = {"Resume race", proceed, "Cancel"};
    for (int i = 0; i < 3; ++i) {
        const UiRect b{x + 7 + float(i) * (bw + 4), y + h - 53, bw, 48};
        menu_button(ui, b, labels[i], selected == i);
        ui.touch_first(b);
        hits.add(b, i);
    }
}

void ResumeMenu::assign(std::vector<Item> items) {
    u64 previous = 0;
    if (index() >= 0 && index() < int(items_.size())) previous = items_[size_t(index())].id;
    items_ = std::move(items);
    int current = 0;
    for (size_t i = 0; previous && i < items_.size(); ++i)
        if (items_[i].id == previous) current = int(i);
    list_.reset(current);
    asking_ = deleting_ = yes_ = false;
}

bool ResumeMenu::clickable(float x, float y) const {
    return asking_ ? cancel_.contains(x, y) || remove_.contains(x, y) : back_.contains(x, y) || list_.at(x, y) >= 0;
}

ResumeMenu::Result ResumeMenu::update(const MenuInput& m, std::span<const MenuAction> actions, double dt) {
    bool back = m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
    for (const auto& a : actions)
        if (a.kind == MenuAction::Kind::Back || (a.kind == MenuAction::Kind::Click && back_.contains(a.x, a.y))) back = true;
    if (asking_) {
        if (m.horizontal()) yes_ = m.horizontal() > 0;
        bool accept = m.pressed(PadButton::Cross);
        for (const auto& a : actions) {
            if (a.kind != MenuAction::Kind::Click) continue;
            if (cancel_.contains(a.x, a.y)) back = true;
            if (remove_.contains(a.x, a.y)) accept = yes_ = true;
        }
        if (!back && !accept) return Result::Wait;
        asking_ = deleting_ = false;
        return !back && yes_ ? Result::Remove : Result::Wait;
    }
    if (back) return Result::Back;
    if (items_.empty()) return Result::Wait;
    const int before = index();
    const int activate = list_.update(m, actions, dt, int(items_.size()));
    if (before != index()) deleting_ = false;
    if (m.horizontal()) deleting_ = !deleting_;
    const auto& current = items_[size_t(index())];
    if (activate < 0) return Result::Wait;
    for (const auto& a : actions) {
        if (a.kind != MenuAction::Kind::Click || list_.at(a.x, a.y) != activate) continue;
        deleting_ = a.x >= delete_x_;
        if (a.x < resume_x_) return Result::Wait;
    }
    if (!deleting_) return current.warning.empty() ? Result::Resume : Result::Wait;
    asking_ = true;
    yes_ = false;
    list_.cancel();
    return Result::Wait;
}

void ResumeMenu::render(Ui& ui, std::string_view message, std::string_view empty) {
    menu_header(ui, "Resume race", {}, &back_);
    UiRect body = menu_body(ui);
    const auto& p = ui.palette();
    const std::string_view warning = items_.empty() ? empty : std::string_view(items_[size_t(index())].warning);
    if (!message.empty()) body = menu_message(ui, body, message, true);
    else if (!warning.empty()) body = menu_message(ui, body, warning);
    const float w = std::clamp(body.w * 0.16f, 82.0f, 120.0f);
    delete_x_ = body.right() - 10 - w;
    resume_x_ = delete_x_ - w;
    list_.draw(ui, body, int(items_.size()), [&](int i, UiRect r, bool selected, bool held) {
        const auto& item = items_[size_t(i)];
        if (selected || held) {
            ui.fill(r.x, r.y, r.w, r.h, p.surface);
            ui.fill(r.x, r.y, 4, r.h, p.edge);
        }
        ui.fill(r.x, r.bottom() - 1, r.w, 1, Color{185,201,239,55});
        const float room = (item.warning.empty() ? resume_x_ : delete_x_) - r.x - 26;
        ui.label({r.x + 14, r.y + 4, room, 27}, item.title, 18, p.ink, 0, FontFace::Title);
        const auto lines = Ui::wrap(item.detail, room * Ui::kBodyEm / 15);
        for (int j = 0; j < std::min(2, int(lines.size())); ++j)
            ui.label({r.x + 14, r.y + 32 + float(j) * 18, room, 18}, lines[size_t(j)], 15, p.muted);
        const float top = r.y + (r.h - 48) / 2;
        if (item.warning.empty()) menu_button(ui, {resume_x_, top, w, 48}, "Resume", selected && !deleting_);
        menu_button(ui, {delete_x_, top, w, 48}, "Delete", selected && deleting_);
    }, false, 76);
    ui.footer("{Up/Down} Race   {Left/Right} Action   {Cross} Choose   {Triangle} Back");
    if (asking_ && !items_.empty()) {
        const auto& item = items_[size_t(index())];
        const std::string lines[] = {item.title, item.detail, "You won't be able to resume this race."};
        menu_dialog(ui, "Delete suspended race?", lines, "Cancel", "Delete", yes_, cancel_, remove_);
    }
}

} // namespace gt3r
