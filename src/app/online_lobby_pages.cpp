// Rules, tires, tuning, opponents and download prompts shared by both lobbies.
#include "app/online_lobby.h"

#include "app/opponent_grid.h"

#include <algorithm>
#include <cstdio>

namespace gt3r {

void OnlineLobby::render_form(Ui& ui, const std::string& title, const std::string& hint, const std::string& text,
                              const std::vector<PageRow>& values, int sel, std::string note, bool warning) {
    const int count = std::max(0, int(values.size()) - 1); // Back remains last in the controller order.
    UiRect back;
    menu_header(ui, title, hint, &back);
    hits_.add(back, kHitBack);
    if (sel == count) ui.fill(back.x, back.bottom() - 3, back.w, 3, ui.palette().edge);
    const auto body = menu_message(ui, menu_body(ui), note, warning);
    const bool help = !text.empty() || (sel >= 0 && sel < count && !values[size_t(sel)].help.empty());
    const UiRect list{body.x, body.y, help ? body.w * 0.62f : body.w, body.h};
    side_table_.rows(ui, list, count, sel, std::exchange(follow_, false), [&](int i, UiRect r, bool on, bool held) {
        const auto& v = values[size_t(i)];
        MenuField field{v.arrows ? MenuField::Style::Choice : MenuField::Style::Action, v.label, v.value};
        field.enabled = v.enabled;
        field.steps = v.arrows;
        auto hit = field.draw(ui, r, on, held, i);
        if (field.enabled) side_table_.add(hit);
    });
    if (help) {
        UiRect info{list.right() + 5, body.y, body.right() - list.right() - 5, body.h};
        ui.fill(info.x, info.y, info.w, info.h, ui.palette().dark);
        info = inset(info, 12, 10);
        MenuClip clip(ui, info);
        auto line = [&](const std::string& str, Color color) {
            if (str.empty()) return;
            for (auto& part : Ui::wrap(str, info.w * Ui::kBodyEm / 15)) {
                ui.label({info.x, info.y, info.w, 19}, part, 15, color);
                info.y += 19;
            }
            info.y += 12;
        };
        if (sel >= 0 && sel < count) {
            const auto& v = values[size_t(sel)];
            line(v.label, ui.palette().bright);
            line(v.help, ui.palette().ink);
            if (v.hint != ">") line(v.hint, ui.palette().ink);
        }
        line(text, ui.palette().muted);
    }
    menu_footer(ui, "{Up/Down} Select    {Left/Right} Change    {Cross} Choose    {Triangle} Back");
}

void OnlineLobby::render_rows_page(Ui& ui, const RowsPage& p, int sel) {
    std::string note;
    bool bad = false;
    for (const auto& n : p.notes) {
        if (!note.empty()) note += "   ";
        note += n.text;
        bad |= n.color.r == colors::kBad.r && n.color.g == colors::kBad.g;
    }
    render_form(ui, p.title, p.hint, p.text, p.rows, sel, std::move(note), bad);
}

void OnlineLobby::render_list_page(Ui& ui, const ListPage& p, int& sel, int&) {
    sel = std::clamp(sel, 0, std::max(0, int(p.rows.size()) - 1));
    render_form(ui, p.title, p.hint, p.text, p.rows, sel, p.warning.empty() ? p.empty : p.warning, !p.warning.empty());
    menu_footer(ui, "{Up/Down} Select    {Left/Right} Change    {L1}/{R1} By ten    {Triangle} Back");
}

void OnlineLobby::reset_cpu_page() {
    cpu_sel_ = 0;
    side_table_.reset();
    choices_.close();
}

OnlineLobby::CpuAction OnlineLobby::update_cpu_page(const MenuInput& m, OpponentGrid& g) {
    CpuAction out;
    const int rows = g.rows();
    const bool host = net::online().is_host();
    if (choices_.active()) {
        const int i = choices_.update(m, pointer_.take(), m.dt());
        if (i >= 0 && host && choice_row_ < rows) {
            g.choose(choice_row_, i);
            out.changed = true;
        }
        return out;
    }
    const auto tap = input(m, side_table_);
    out.back = tap.back || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle);
    if (out.back || !rows) return out;
    cpu_sel_ = std::clamp(cpu_sel_, 0, rows - 1);
    const bool tapped = tap.row >= 0 && tap.row < rows;
    if (tapped) {
        cpu_sel_ = tap.row;
        if (host && !tap.step && (cpu_sel_ < OpponentGrid::kLineup || tap.value)) {
            std::string title;
            int current = 0;
            auto options = g.options(cpu_sel_, current, title);
            choice_row_ = cpu_sel_;
            choices_.open(std::move(title), std::move(options), current);
            return out;
        }
    } else if (const int v = m.vertical()) {
        cpu_sel_ = (cpu_sel_ + v + rows) % rows;
        out.moved = follow_ = true;
    }
    const int h = tapped ? tap.step : m.horizontal();
    const bool cross = tapped ? !tap.step : m.pressed(PadButton::Cross);
    if (host && (h || cross)) {
        const int who = g.action(cpu_sel_, h, cross);
        if (who == OpponentGrid::kNobody) out.changed = true;
        else if (who != OpponentGrid::kPlayer) out.pick = who;
    }
    return out;
}

void OnlineLobby::render_cpu_page(Ui& ui, OpponentGrid& g, int room) {
    const net::Session& ns = net::online();
    const bool host = ns.is_host();
    g.set_texts("CPU cars", "Players start", "Players   /   " + std::to_string(ns.players().size()));
    UiRect back;
    menu_header(ui, "Opponents", host ? std::to_string(g.shown()) + " of " + std::to_string(room) + " places" : "Set by host", &back);
    hits_.add(back, kHitBack);
    const UiRect body = menu_body(ui);
    side_table_.rows(ui, body, g.rows(), cpu_sel_, std::exchange(follow_, false), [&](int i, UiRect box, bool on, bool held) {
        auto place = g.draw_field(ui, i, box, i, on, held);
        if (host) side_table_.add(place);
    });
    if (!g.rows()) menu_note(ui, {body.x, body.y, body.w, ui.row_height()}, "This grid is full.");
    menu_footer(ui, host ? "{Up/Down} Select    {Left/Right} Change    {Cross} Choose car    {Triangle} Back" :
                           "{Up/Down} Scroll    {Triangle} Back");
    choices_.draw(ui);
}

std::optional<bool> OnlineLobby::download_answer(const MenuInput& m, bool course) {
    const std::optional<bool> answer = prompt_answer(m);
    if (answer) prompt_ = {};
    return answer;
}

std::optional<bool> OnlineLobby::prompt_answer(const MenuInput& m) {
    bool yes = m.pressed(PadButton::Cross), no = m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle);
    prompt_.tick(m.dt());
    for (const auto& a : pointer_.take()) {
        if (prompt_.input(a)) continue;
        if (a.kind == MenuAction::Kind::Back) no = true;
        if (a.kind == MenuAction::Kind::Click) {
            if (const auto* h = hits_.at(a.x, a.y)) {
                yes |= h->id == kHitPromptYes;
                no |= h->id == kHitPromptNo;
            }
        }
    }
    if (no || yes) return !no;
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
    char size[32];
    if (q.bytes < 1024.0 * 1024.0) std::snprintf(size, sizeof size, "%.0f KiB", std::max(1.0, q.bytes / 1024.0));
    else std::snprintf(size, sizeof size, "%.1f MiB", q.bytes / (1024.0 * 1024.0));
    const bool livery = q.kind == DownloadKind::Livery, wheels = q.kind == DownloadKind::Wheels, course = q.kind == DownloadKind::Course;
    const std::string title = course ? "Download course?" : livery ? "Save livery?" : q.pair ? "Install wheel mods?" : wheels ? "Install wheel mod?" : "Install car mod?";
    const std::array<std::string, 3> lines{std::string(size) + "   /   " + q.player, q.name,
        course ? "Everyone needs this course. Declining leaves the lobby." : livery ? "Skip to use the base paint." : wheels ? "Skip to use local wheels." : "Skip to use the stock car."};
    UiRect no, yes;
    menu_dialog(ui, title, lines, course ? "Leave lobby" : "Skip", "Download", true, no, yes, &prompt_);
    hits_.clear();
    hits_.add(yes, kHitPromptYes);
    hits_.add(no, kHitPromptNo);
    menu_footer(ui, course ? "{Cross} Download    {Circle} Leave lobby" : "{Cross} Download    {Circle} Skip");
}

void OnlineLobby::render_download_progress(Ui& ui, const std::string& name, u32 received, u32 total) {
    if (!total) return;
    const auto r = menu_body(ui);
    const float fraction = std::min(1.0f, float(received) / float(total));
    menu_note(ui, {r.x, r.bottom() - 31, r.w, 31}, "Downloading   " + std::to_string(int(100 * fraction)) + "%   " + name);
    ui.fill(r.x, r.bottom() - 3, r.w * fraction, 3, ui.palette().edge);
}

} // namespace gt3r
