// The pages every game's lobby has alike (online_lobby.h): a page of rows (the car rules, the allowed tires), a longer list that
// scrolls by rows (the car's settings), the CPU cars' lineup, and the question before another player's files are downloaded.

#include "app/online_lobby.h"

#include "app/lobby_pickers.h"
#include "app/opponent_grid.h"

#include <algorithm>
#include <cstdio>

namespace gt3r {

namespace {

constexpr float kRowsY = 52, kRowsH = 18, kRowsGap = 6;
constexpr float kListY = 52, kListH = 15;
constexpr float kCpuX = 40, kCpuR = 600, kCpuY = 50, kCpuBottom = 292; // (the lineup scrolls between Y and Bottom)

} // namespace

// ---- A page of rows

void OnlineLobby::render_rows_page(Ui& ui, const RowsPage& p, int sel) {
    ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
    themed_header(ui, p.title, p.hint, kRed);
    ui.text(24, 30, p.text, colors::kDim);
    const int n = int(p.rows.size());
    float gap = 0;
    for (int i = 0; i < n; ++i) {
        const PageRow& r = p.rows[size_t(i)];
        if (r.gap) gap = kRowsGap;
        draw_row(ui, i, kRowsY + float(i) * kRowsH + gap, i == sel, r.label, r.value, r.enabled, r.arrows, p.value_x, 620, 0, r.hint);
    }
    const float y = kRowsY + float(n) * kRowsH + 14;
    if (sel >= 0 && sel < n && !p.rows[size_t(sel)].help.empty()) ui.text(36, y, Ui::clip(p.rows[size_t(sel)].help, 580), colors::kDim);
    for (const PageNote& note : p.notes) ui.text(36 + note.x, y + note.y, note.text, note.color);
    footer_actions(ui, p.keys, {{"{Triangle}: " + p.back, 0}}, hits_, kHitFooter, pointer_);
}

// ---- A list that scrolls by rows

void OnlineLobby::render_list_page(Ui& ui, const ListPage& p, int& sel, int& top) {
    ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
    themed_header(ui, p.title, p.hint, kRed);
    ui.text(24, 30, p.text, colors::kDim);
    const int n = int(p.rows.size());
    sel = std::clamp(sel, 0, std::max(0, n - 1));
    if (sel < top) top = sel;
    if (sel >= top + kListVisible) top = sel - kListVisible + 1;
    top = std::clamp(top, 0, std::max(0, n - kListVisible));
    for (int i = top; i < n && i < top + kListVisible; ++i) {
        const PageRow& r = p.rows[size_t(i)];
        draw_row(ui, i, kListY + float(i - top) * kListH + (r.gap ? kRowsGap : 0), i == sel, r.label, r.value, r.enabled, r.arrows, p.value_x, 620);
    }
    if (n > kListVisible)
        ui.text_right(Ui::kWidth - 24, kListY + float(kListVisible) * kListH + 8,
                      std::to_string(top + 1) + "-" + std::to_string(std::min(n, top + kListVisible)) + " of " + std::to_string(n), colors::kDim);
    if (!p.empty.empty()) ui.text(36, kListY + float(n) * kListH + 14, p.empty, colors::kDim);
    if (!p.warning.empty()) ui.text(36, kListY + float(std::min(n, kListVisible)) * kListH + 24, p.warning, colors::kBad);
    footer_actions(ui, p.keys, {{"{Triangle}: " + p.back, 0}}, hits_, kHitFooter, pointer_);
}

float OnlineLobby::list_row_height() { return kListH; }

// ---- The CPU cars

// The lineup scrolled into its column (`follow`: the focused row in view).
void OnlineLobby::clamp_cpu_scroll(const OpponentGrid& g, bool follow) {
    float top = 0, at = 0, h = 0;
    for (int r = 0; r < g.rows(); ++r) {
        if (r == cpu_sel_) at = top, h = g.row_h(r);
        top += g.row_h(r);
    }
    const float view = kCpuBottom - kCpuY;
    if (follow && h > 0) {
        if (at < cpu_scroll_) cpu_scroll_ = at;
        else if (at + h > cpu_scroll_ + view) cpu_scroll_ = at + h - view;
    }
    cpu_scroll_ = std::clamp(cpu_scroll_, 0.0f, std::max(0.0f, top - view));
}

void OnlineLobby::reset_cpu_page() {
    cpu_sel_ = 0, cpu_scroll_ = 0;
    drag_scroll_ = -1;
}

OnlineLobby::CpuAction OnlineLobby::update_cpu_page(const MenuInput& m, OpponentGrid& g) {
    CpuAction out;
    const int rows = g.rows(), page = page_;
    bool back = false;
    auto act = [&](int row, int h, bool cross) {
        if (net::online().is_host() && (h || cross)) {
            const int who = g.action(row, h, cross);
            if (who == OpponentGrid::kNobody) out.changed = true;
            else if (who != OpponentGrid::kPlayer) out.pick = who;
        }
        return out.pick < 0 && page_ == page;
    };
    row_pointer(cpu_sel_, [&](int row, int h, bool cross) {
        if (row < 0) {
            back = true;
            return false;
        }
        return act(row, h, cross);
    }, rows, &back, &cpu_scroll_);
    out.back = back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
    if (out.back || out.pick >= 0 || rows == 0) return out;
    if (const int v = m.vertical()) {
        cpu_sel_ = (cpu_sel_ + v + rows) % rows;
        out.moved = true;
        clamp_cpu_scroll(g, true);
    }
    cpu_sel_ = std::clamp(cpu_sel_, 0, rows - 1);
    const int h = m.horizontal();
    const bool cross = m.pressed(PadButton::Cross);
    if (h || cross) act(cpu_sel_, h, cross);
    return out;
}

void OnlineLobby::render_cpu_page(Ui& ui, OpponentGrid& g, int room) {
    const net::Session& ns = net::online();
    const bool host = ns.is_host();
    g.set_texts(host ? "Add / remove CPU cars" : "CPU cars", "Players start", "The players (" + std::to_string(ns.players().size()) + ")");
    ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, colors::kBackground);
    themed_header(ui, "CPU CARS", host ? "Manage the grid and individual opponents" : "Set by host", kBlue);
    lobby_panel(ui, {24, 27, 592, 272}, kBlue);
    ui.text(kCpuX + 6, 31, "GRID SETTINGS & CPU LINEUP", colors::kText);
    ui.text_right(kCpuR, 31, std::to_string(g.shown()) + " CPU cars", colors::kText);
    constexpr ValueArrowStyle previous{kMuted.fill, kLobbyBorder, kBlue.fill, kBlue.edge, "<"};
    constexpr ValueArrowStyle next{kMuted.fill, kLobbyBorder, kBlue.fill, kBlue.edge, ">"};
    clamp_cpu_scroll(g, false);
    float y = kCpuY - cpu_scroll_;
    if (g.rows() == 0) ui.text(kCpuX, kCpuY, "This course's grid is full: no room for CPU cars.", colors::kDim);
    float content = 0;
    for (int r = 0; r < g.rows(); ++r) {
        const UiRect rect{kCpuX, y, kCpuR - kCpuX, g.row_h(r)};
        if (rect.y >= kCpuY - 0.5f && rect.y + rect.h <= kCpuBottom + 0.5f) {
            OpponentGrid::RowTheme theme{r < OpponentGrid::kLineup ? kMuted.fill : r % 2 ? kLobbyPanel : kLobbyStripe, kBlue.fill, kBlue.edge, previous, next};
            if (r == OpponentGrid::kCountRow) {
                theme.left = {kRed.fill, kRed.edge, kRed.fill, colors::kText, "-"};
                theme.right = {kGreen.fill, kGreen.edge, kGreen.fill, colors::kText, "+"};
            }
            g.render_row(ui, r, rect, r == cpu_sel_, {hits_, pointer_, kHitRow, kHitLeft, kHitRight, r}, &theme);
        }
        y += g.row_h(r);
        content += g.row_h(r);
    }
    ui.scrollbar(UiRect{kCpuX, kCpuY, kCpuR - kCpuX + 8, kCpuBottom - kCpuY}, content, cpu_scroll_);
    y = std::min(y, kCpuBottom);
    // What the row under the cursor does.
    std::string help;
    const int rows = g.rows();
    const int row = rows ? std::clamp(cpu_sel_, 0, rows - 1) : -1;
    if (row == OpponentGrid::kCountRow) help = host ? "Room for " + std::to_string(room) + " CPU cars on this course's grid" : "The host's CPU cars";
    else if (row == OpponentGrid::kPlaceRow) help = "Where the players start in the grid";
    else if (row == OpponentGrid::kSkillRow) help = "Set every CPU car's skill at once";
    else if (row >= OpponentGrid::kLineup && g.who(row) != OpponentGrid::kPlayer)
        help = host ? "{Cross}: change car and color   {Left/Right}: change skill" : "";
    if (!help.empty()) ui.text(kCpuX + 6, std::max(y + 6, 300.0f), Ui::clip(help, kCpuR - kCpuX), colors::kDim);
    footer_actions(ui, host ? "{Up/Down}: choose   {Left/Right}: change" : "{Up/Down}: choose", {{"{Triangle}: back to the lobby", 0}}, hits_, kHitFooter, pointer_);
    ui.fill(0, ui.height() - 16, ui.width(), 1, kLobbyBorder);
}

// ---- A download asked for

std::optional<bool> OnlineLobby::download_answer(const MenuInput& m) {
    bool yes = m.pressed(PadButton::Cross), no = m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle);
    using K = PointerInput::Action::Kind;
    for (const PointerInput::Action& a : pointer_.take())
        if (a.kind == K::Click)
            if (const HitArea* h = hits_.at(a.x, a.y)) {
                yes = yes || h->id == kHitPromptYes;
                no = no || h->id == kHitPromptNo;
            }
    if (yes) return true;
    if (no) return false;
    return std::nullopt;
}

void OnlineLobby::render_wheel_question(Ui& ui, const std::string& player, const game::WheelOffers& wheels) {
    DownloadQuestion q{DownloadKind::Wheels, player, {}, 0, wheels.size() == 2};
    for (const auto& wheel : wheels) {
        if (!q.name.empty()) q.name += " + ";
        q.name += wheel.label;
        q.bytes += wheel.size;
    }
    render_download_question(ui, q);
}

void OnlineLobby::render_download_question(Ui& ui, const DownloadQuestion& q) {
    const float w = 440, h = 112, x = (Ui::kWidth - w) / 2, y = 116;
    ui.fill(0, 20, Ui::kWidth, Ui::kHeight - 36, Color{0, 0, 0, 120}); // modal
    ui.fill_round(x, y, w, h, 8, colors::kPanel);
    ui.frame_round(x, y, w, h, 8, 1, colors::kOutline);
    char size[32];
    if (q.bytes < 1024.0 * 1024.0) std::snprintf(size, sizeof size, "%.0f KiB", std::max(1.0, q.bytes / 1024.0));
    else std::snprintf(size, sizeof size, "%.1f MiB", q.bytes / (1024.0 * 1024.0));
    const bool livery = q.kind == DownloadKind::Livery, wheels = q.kind == DownloadKind::Wheels, course = q.kind == DownloadKind::Course;
    const std::string action = livery ? "Save " : "Install ";
    const std::string item = course ? "'s course mod?" : livery ? "'s livery?" : q.pair ? "'s wheel mods?" : wheels ? "'s wheel mod?" : "'s car mod?";
    const char* fallback = course ? "You need this course to stay in the lobby."
                         : livery ? "If you skip, you'll see the base paint color."
                         : wheels ? "If you skip, you'll see the stock wheels."
                                  : "If you skip, you'll see the stock car.";
    const std::string amount = "  (" + std::string(size) + ")";
    // Keep the item type and size visible even with a long player or mod name.
    ui.text_center_in(x, w, y + 14, action + Ui::clip(q.player, w - 32 - Ui::text_width(action + item)) + item, colors::kText);
    ui.text_center_in(x, w, y + 32, Ui::clip(q.name, w - 32 - Ui::text_width(amount)) + amount, colors::kAccent);
    ui.text_center_in(x, w, y + 50, fallback, colors::kDim);
    const UiRect yes{x + w / 2 - 170, y + 74, 160, 24}, no{x + w / 2 + 10, y + 74, 160, 24};
    ui.button(yes, "{Cross}: download", hovering(pointer_, yes), false, true);
    ui.button(no, course ? "{Circle}: leave lobby" : "{Circle}: skip", hovering(pointer_, no), false);
    hits_.add({0, 0, Ui::kWidth, Ui::kHeight}, -1); // nothing behind the question
    hits_.add(yes, kHitPromptYes);
    hits_.add(no, kHitPromptNo);
}

void OnlineLobby::render_download_progress(Ui& ui, const std::string& name, u32 received, u32 total) {
    const std::string progress = " (" + std::to_string(int(100.0 * received / total)) + "%)";
    ui.text_center(Ui::kHeight - 48, Ui::clip("Downloading " + name, ui.width() - 32 - Ui::text_width(progress)) + progress, colors::kAccent);
}

} // namespace gt3r
