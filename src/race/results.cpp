#include "race/results.h"

#include "base/ee_float.h"
#include "base/log.h"
#include "formats/menu/mbl.h"
#include "game/data/car_database.h"
#include "menu/menu_text.h"
#include "race/hud.h"
#include "race/machine_test.h"
#include "race/time_text.h"
#include "vfs/vfs.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace gt3r::race {

namespace {

constexpr float kMenuW = 640, kMenuH = 448;

// Menu frame (640x448, y down) -> UI coordinates inside `dst`.
struct Frame {
    SDL_FRect dst;
    float x(float mx) const { return dst.x + mx * dst.w / kMenuW; }
    float y(float my) const { return dst.y + my * dst.h / kMenuH; }
    float sx() const { return dst.w / kMenuW; }
    float sy() const { return dst.h / kMenuH; }
};

// `game`: `s` is game text (a database name: escapes and JIS pairs, drawn as the game draws them).
constexpr bool kGameText = true;

void text(SDL_Renderer*, text::GameFonts& fonts, const Frame& f, float mx, float my, const std::string& s,
          const char* font, float scale_x, float scale_y, SDL_Color c, text::HAlign a, text::VAlign v = text::VAlign::Top,
          bool game = false) {
    text::TextStyle st;
    text::GameFont* g = fonts.resolve(font, st);
    if (!g) return;
    st.scale_x *= scale_x * f.sx();
    st.scale_y *= scale_y * f.sy();
    st.color = c;
    st.align = a;
    st.valign = v;
    if (game) g->draw_game(f.x(mx), f.y(my), s, st);
    else g->draw(f.x(mx), f.y(my), s, st);
}

// GS alpha in 0x80 units -> SDL's 0..255 (above 0x80 drawn as 0x80).
u8 alpha_u8(int a128) { return u8(std::lround(255.0 * std::clamp(a128, 0, 0x80) / 128.0)); }

// A wash in GT3's blend 0x42, the GS's (0 - Cs) x As + Cd: the colour times the alpha (0x80 units) is taken off the
// frame, clamped at 0. It darkens the picture (to black where the colour is the larger) instead of mixing it toward
// the colour. A renderer without the subtraction gets a black wash of the same alpha.
void subtract_wash(SDL_Renderer* r, const SDL_FRect& dst, u8 cr, u8 cg, u8 cb, int alpha128) {
    if (alpha128 <= 0) return;
    static const SDL_BlendMode kSubtract =
        SDL_ComposeCustomBlendMode(SDL_BLENDFACTOR_SRC_ALPHA, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_REV_SUBTRACT,
                                   SDL_BLENDFACTOR_ZERO, SDL_BLENDFACTOR_ONE, SDL_BLENDOPERATION_ADD);
    const u8 a = alpha_u8(alpha128);
    if (SDL_SetRenderDrawBlendMode(r, kSubtract)) {
        SDL_SetRenderDrawColor(r, cr, cg, cb, a);
    } else {
        SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(r, 0, 0, 0, a);
    }
    SDL_RenderFillRect(r, &dst);
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
}

// The element's box in menu units (pmb: x/y = bottom-left, y up) at a new top edge.
SDL_FRect box_at_top(const menu::Element& e, float y_top) { return {e.x, kMenuH - y_top - e.h, e.w, e.h}; }

const menu::Element* find(const menu::Page& p, const std::string& name) {
    for (const menu::Layer& l : p.layers) {
        for (const menu::Element& e : l.elements)
            if (e.name == name) return &e;
        for (const menu::Element& e : l.widgets)
            if (e.name == name) return &e;
    }
    for (const menu::Element& e : p.items)
        if (e.name == name) return &e;
    return nullptr;
}

} // namespace

std::string result_car_name(const data::CarDatabase& db, const std::string& label, bool full) {
    std::string car = db.car(label) ? label : "";
    if (car.empty())
        if (const data::CarVariant* v = db.variant(label)) car = v->car;
    if (car.empty())
        for (const data::CarVariant& v : db.arcade_cars())
            if (v.label == label) car = v.car;
    const data::Car* c = db.car(car);
    if (!c || c->latin_name.empty()) return label;
    std::string n = c->latin_name;
    const std::string& alt = c->latin_name_alt;
    if (full && !alt.empty() && alt.find_first_not_of(' ') != std::string::npos) n += " " + alt;
    return n;
}

std::string result_time_text(bool winner, bool finished, double time, double winner_time, int laps_behind) {
    if (!finished) return "Running...";
    if (winner) return " " + menu_time_text(time);
    if (laps_behind > 0) return "+" + std::to_string(laps_behind) + (laps_behind < 2 ? " lap" : " laps");
    // The gap of the two times in milliseconds, in the menus' format.
    const long long gap = std::llround(time * 1000.0) - std::llround(winner_time * 1000.0);
    return "+" + menu_time_text(u32(std::max(0LL, gap)));
}

// --- ResultsOverlay -------------------------------------------------------------------

bool ResultsOverlay::load(const Vfs& vfs, SDL_Renderer* r, const std::string& lang) {
    try {
        scene_ = menu::MenuScene::load(vfs, "menu/" + lang + "/result1.pmb");
    } catch (const std::exception& e) {
        LOG_WARN("Results: %s", e.what());
        scene_.reset();
        return false;
    }
    renderer_ = std::make_unique<menu::MenuRenderer>(r);
    renderer_->set_scene(&*scene_);
    return true;
}

// --- Championship pages ----------------------------------------------------------------

int championship_points(int place, std::span<const int> table) {
    static constexpr int kPoints[6] = {10, 6, 4, 3, 2, 1};
    if (!table.empty()) return place >= 0 && size_t(place) < table.size() ? table[size_t(place)] : 0;
    return place >= 0 && place < 6 ? kPoints[place] : 0;
}

std::string result_points_text(char sign, int points, std::string_view lang) {
    std::string s = std::string(1, sign) + std::to_string(points);
    if (lang == "JP") return s + " pt";
    return s + (points < 2 ? "pt" : "pts");
}

std::vector<size_t> total_points_order(std::span<const int> before, std::vector<int>& totals, std::span<const int> table) {
    totals.assign(before.size(), 0);
    std::vector<size_t> order;
    for (size_t i = 0; i < before.size(); ++i) {
        totals[i] = before[i] + championship_points(int(i), table);
        // After every row with at least as many points: a tie stays in finishing order.
        size_t at = 0;
        while (at < order.size() && totals[order[at]] >= totals[i]) ++at;
        order.insert(order.begin() + std::ptrdiff_t(at), i);
    }
    return order;
}

void ResultPanelFlow::reset(bool championship) {
    *this = ResultPanelFlow{};
    championship_ = championship;
    timer_ = championship ? 10.0 : 15.0;
}

bool ResultPanelFlow::update(double now, size_t rows, bool all_done, bool confirm) {
    const double dt = std::max(0.0, now - last_);
    last_ = now;
    all_done_ = all_done_ || all_done;
    if (close_start_ >= 0) {
        if (now - close_start_ < kFadeOut) return false;
        // The fade-out is done: the next page opens at once, its window's clock from 0.
        page_ = page_ == ResultPage::Results ? ResultPage::Points : ResultPage::TotalPoints;
        page_start_ = now;
        close_start_ = -1;
        timer_ = page_ == ResultPage::Points ? 10.0 : 15.0;
        if (page_ == ResultPage::TotalPoints) all_done_ = true;
        return false;
    }
    const double delay = page_ == ResultPage::Results ? kResultsDelay : 0.0;
    if (now - page_start_ <= ResultsOverlay::fully_shown_time(rows, delay)) return false;
    if (all_done_) timer_ -= dt;
    if (!confirm && timer_ >= 0) return false;
    if (!championship_ || page_ == ResultPage::TotalPoints) return true;
    close_start_ = now;
    return false;
}

ResultPanelView ResultPanelFlow::view(double now) const {
    ResultPanelView v;
    v.page = page_;
    v.t = now - page_start_;
    v.delay = page_ == ResultPage::Results ? kResultsDelay : 0.0;
    if (close_start_ >= 0) v.alpha = float(std::clamp(1.0 - (now - close_start_) / kFadeOut, 0.0, 1.0));
    return v;
}

void ResultsOverlay::draw(SDL_Renderer* r, text::GameFonts& fonts, const std::vector<ResultRow>& rows,
                          const ResultPanelView& view, const SDL_FRect& dst, std::vector<SDL_FRect>* icons) {
    if (icons) icons->assign(rows.size(), SDL_FRect{0, 0, 0, 0});
    const double t = view.t - view.delay; // seconds since the title bar's start
    if (!scene_ || t < 0 || view.alpha <= 0 || scene_->file().pages.empty()) return;
    const menu::Page& page = scene_->file().pages[0];
    const char* title_name = view.page == ResultPage::Points        ? "b_title_point"
                             : view.page == ResultPage::TotalPoints ? "b_title_total_point"
                                                                    : "b_title_result";
    const menu::Element* title = find(page, title_name);
    const menu::Element* bar = find(page, "b_bar");
    const menu::Element* strip = find(page, "z_8_black1");
    const menu::Element* term = find(page, "b_term");
    const menu::Element* term_strip = find(page, "z8_black8");
    const menu::Element* seiko = find(page, "z9_seiko");
    if (!title || !bar) return;
    Frame f{dst};
    // The rows shown (GT3's races have 6 cars, room for kShownRows): a bigger field's first kShownRows - 1 and the player's
    // row, each with its own place.
    std::vector<size_t> shown;
    for (size_t i = 0; i < rows.size() && shown.size() < kShownRows; ++i) shown.push_back(i);
    if (rows.size() > kShownRows) {
        const auto mine = std::find_if(rows.begin(), rows.end(), [](const ResultRow& w) { return w.player; });
        if (mine != rows.end() && size_t(mine - rows.begin()) >= kShownRows) shown.back() = size_t(mine - rows.begin());
    }
    size_t n = shown.size();
    // Bars: title (52 high) at y 44, then the rows and the term bar unroll downwards: each
    // bar's centre approaches (hPrev + hOwn) / 2 below the previous one by 0.19 per frame.
    // Without per-frame state we evaluate the closed form of that approach.
    auto slide = [](double since) {
        if (since <= 0) return 0.0f;
        double frames = since * 60.0;
        return float(1.0 - std::pow(1.0 - 0.19, frames));
    };
    auto fade = [](double since, double rate) { return float(std::clamp(since * rate, 0.0, 1.0)); };
    float title_top = 44;
    std::vector<menu::ElementDraw> list;
    auto add = [&](const menu::Element* e, float y_top, float alpha, float clip_top) {
        if (!e) return;
        menu::ElementDraw d;
        d.element = e;
        d.has_box = true;
        d.box = box_at_top(*e, y_top);
        d.alpha = alpha * view.alpha;
        d.has_clip = true;
        d.clip = {0, 0, kMenuW, kMenuH - clip_top}; // nothing above the previous bar's centre line
        list.push_back(d);
    };
    float title_alpha = fade(t, 2.0);
    add(title, title_top, title_alpha, 0);
    float prev_centre = title_top + title->h / 2, prev_h = title->h;
    std::vector<float> row_top(n), row_alpha(n);
    for (size_t i = 0; i <= n; ++i) {
        bool is_term = i == n;
        double start = 1.0 + 0.12 * double(i);
        if (t < start) break;
        const menu::Element* e = is_term ? term : bar;
        if (!e) break;
        float target = (prev_h + e->h) / 2;
        float centre = prev_centre + target * slide(t - start);
        float top = centre - e->h / 2;
        float alpha = fade(t - start, is_term ? 2.0 : 2.5);
        add(e, top, alpha, prev_centre);
        add(is_term ? term_strip : strip, top, alpha, prev_centre);
        if (is_term) add(seiko, top + 2, alpha, prev_centre);
        else row_top[i] = top, row_alpha[i] = alpha;
        prev_centre = centre;
        prev_h = e->h;
    }
    // The title bar's text ("RACE RESULTS", sw_20#1) in the game font.
    if (fonts.loaded() && !drawer_set_) renderer_->set_text_drawer(menu::make_game_font_drawer(fonts)), drawer_set_ = true;
    renderer_->draw_elements(list, menu::RenderOptions{false, false, true, true}, dst);
    // Row texts (game fonts): rank, car name (t_car_name x 132 + the 12-unit text inset),
    // time (t_time right edge 612 - 12; the reference capture).
    for (size_t i = 0; i < n; ++i) {
        if (row_alpha[i] * view.alpha <= 0) continue;
        const size_t k = shown[i];
        u8 a = u8(255 * row_alpha[i] * view.alpha);
        SDL_Color others{0xCC, 0xCC, 0xCC, a}, mine{0xFF, 0xC8, 0x00, a};
        SDL_Color c = rows[k].player ? mine : others;
        float y = row_top[i] + 18;
        text(r, fonts, f, 24 + 18, y, std::to_string(k + 1), "rank#1", 0.5f, 0.5f, others, text::HAlign::Center,
             text::VAlign::Middle);
        if (icons) (*icons)[k] = {f.x(66), f.y(y - 13), 58 * f.sx(), 26 * f.sy()}; // car picture at 66..124
        text(r, fonts, f, 144, y, rows[k].name, "sw_16#1", 0.87f, 1.0f, c, text::HAlign::Left,
             text::VAlign::Middle, kGameText);
        text(r, fonts, f, 600, y, rows[k].time, "sw_16#1", 0.87f, 1.0f, c, text::HAlign::Right, text::VAlign::Middle);
    }
}

// --- TimeTrialOverlay -------------------------------------------------------------------

int record_rank(const std::vector<double>& table, double value, bool higher_is_better) {
    for (int i = 0; i < kRecordPlaces; ++i) {
        if (size_t(i) >= table.size()) return i;
        const double e = table[size_t(i)];
        if (higher_is_better ? e <= value : e >= value) return i;
    }
    return -1;
}

bool sets_record(const RecordFinish& f) {
    if (!f.player || f.replay || f.failed || f.time < 0) return false;
    return f.session_best < 0 || std::llround(f.time * 1000.0) <= std::llround(f.session_best * 1000.0);
}

bool locks_retry(const RecordFinish& f) { return sets_record(f) && f.result != 0; }

const char* TimeTrialOverlay::record_label(int rank, bool speed) {
    if (rank < 0 || rank >= kRecordPlaces) return nullptr;
    return rank == 0 ? "NEW RECORD" : speed ? "RECORD SPEED" : "RECORD TIME";
}

void TimeTrialOverlay::draw(SDL_Renderer* r, text::GameFonts& fonts, double t, const Data& d, const SDL_FRect& dst) {
    if (t < kShowDelay) return;
    Frame f{dst};
    SDL_Color amber{208, 128, 24, 255}, shadow{0, 0, 0, 255}; // GS 0x801880D0
    auto both = [&](float x, float y, const std::string& s, const char* font, float sc, SDL_Color c, text::HAlign a) {
        text(r, fonts, f, x + 2, y + 2, s, font, sc, sc, shadow, a);
        text(r, fonts, f, x, y, s, font, sc, sc, c, a);
    };
    if (const char* label = record_label(d.rank, d.speed)) {
        static const char* const kRank[] = {"1st", "2nd", "3rd", "4th", "5th", "6th", "7th", "8th", "9th", "10th", "11th", "12th"};
        both(320, 150, kRank[d.rank], "rank", 1, amber, text::HAlign::Center);
        // The label flickers every frame between orange and light grey.
        bool odd = int(t * 60) & 1;
        SDL_Color flick = odd ? SDL_Color{204, 102, 0, 255} : SDL_Color{208, 208, 208, 255};
        both(320, 200, label, "sw_20", 1, flick, text::HAlign::Center);
    }
    if (d.speed) { // the top-speed test: "Max Speed" further left, the speed further right
        both(160, 270, "Max Speed", "sw_16#1", 1, amber, text::HAlign::Left);
        both(480, 266, record_speed_text(d.value, d.imperial), "sw_20#1", 1.3f, amber, text::HAlign::Right);
        return;
    }
    both(200, 270, "Lap", "sw_16#1", 1, amber, text::HAlign::Left);
    both(440, 266, menu_time_text(d.value), "sw_20#1", 1.3f, amber, text::HAlign::Right); // (no time: kNoTimeText)
}

// --- LicenseResultOverlay ------------------------------------------------------------

int LicenseResultOverlay::skippable_from(int medal, bool time_trial) {
    if (medal >= 0) return model_start(medal) + kTextFrames + kHold;
    return time_trial ? fail_text_start() + kTextFrames + kHold : -1;
}

int LicenseResultOverlay::end_frame(int medal, bool time_trial) {
    if (medal >= 0) return model_start(medal) + kTextFrames + 2 * kHold;
    return fail_text_start() + kTextFrames + kHold + (time_trial ? 240 : 48);
}

float LicenseResultOverlay::model_weight(int frame, int medal) {
    return std::clamp(float(frame - model_start(medal)) / 60.0f, 0.0f, 1.0f);
}

void LicenseResultOverlay::draw_dim(SDL_Renderer* r, int frame, const SDL_FRect& dst) {
    float t1 = std::clamp(float(frame - kDimStart) / float(kDimFrames), 0.0f, 1.0f);
    if (t1 <= 0) return;
    SDL_SetRenderDrawBlendMode(r, SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(r, 0, 0, 0, u8(std::lround(255.0f * t1 / 3.0f)));
    SDL_RenderFillRect(r, &dst);
}

void LicenseResultOverlay::draw_medal(SDL_Renderer* r, text::GameFonts& fonts, int frame, int medal, double time,
                                      const SDL_FRect& dst) {
    if (medal < 0 || medal > 2) return;
    int s = model_start(medal);
    if (frame < s) return;
    Frame f{dst};
    static const SDL_Color kColors[] = {{255, 215, 0, 255}, {224, 238, 224, 255}, {208, 150, 122, 255}};
    static const char* const kWords[] = {"GOLD", "SILVER", "BRONZE"};
    float t2 = std::clamp(float(frame - s) / 30.0f, 0.0f, 1.0f); // the word: alpha 0 -> 0x80
    float ft = std::clamp(float(frame - s) / 60.0f, 0.0f, 1.0f); // the time's fader
    SDL_Color c = kColors[medal];
    SDL_Color shadow{0, 0, 0, u8(255 * t2)};
    c.a = u8(255 * t2);
    text(r, fonts, f, 320, 336, kWords[medal], "sw_20", 1.25f, 1.25f, shadow, text::HAlign::Center, text::VAlign::Middle);
    text(r, fonts, f, 322, 334, kWords[medal], "sw_20", 1.25f, 1.25f, c, text::HAlign::Center, text::VAlign::Middle);
    SDL_Color tc = kColors[medal];
    tc.a = u8(255 * ft);
    text(r, fonts, f, 320, 112, Hud::format_time(time), "sw_20", 1.25f, 1.25f, tc, text::HAlign::Center, text::VAlign::Middle);
}

void LicenseResultOverlay::draw_fail(SDL_Renderer* r, text::GameFonts& fonts, int frame, const std::string& msg, double time,
                                     const SDL_FRect& dst) {
    float t1 = std::clamp(float(frame - kFailDelay) / float(kWashFrames), 0.0f, 1.0f);
    if (t1 <= 0) return;
    // The wash (LicenseExaminationMessages::vf5): (160, 160, 255) at alpha (int(t1 x 128) & 0xFF) >> 1, at most
    // 0x40, subtracted from the frame (blend 0x42): darker, the blue gone first.
    subtract_wash(r, dst, 160, 160, 255, (int(t1 * 128.0f) & 0xFF) >> 1);
    int s = fail_text_start();
    if (frame < s) return;
    Frame f{dst};
    float t2 = std::clamp(float(frame - s) / 30.0f, 0.0f, 1.0f);
    float ft = std::clamp(float(frame - s) / 60.0f, 0.0f, 1.0f);
    SDL_Color c{160, 192, 64, alpha_u8(int(t2 * 128.0f) & 0xFF)}; // int(t2 x 128) in 0x80 units
    float split = float(int((1 - t2) * 30));
    text(r, fonts, f, 320, 224 - split, msg, "sw_20", 1.25f, 1.25f, c, text::HAlign::Center, text::VAlign::Middle, kGameText);
    if (split > 0)
        text(r, fonts, f, 320, 224 + split, msg, "sw_20", 1.25f, 1.25f, c, text::HAlign::Center, text::VAlign::Middle,
             kGameText);
    if (time >= 0) {
        SDL_Color tc{160, 192, 64, u8(255 * ft)};
        text(r, fonts, f, 320, 140, Hud::format_time(time), "sw_20", 1.25f, 1.25f, tc, text::HAlign::Center, text::VAlign::Middle);
    }
}

// --- ConceptExamMessage ----------------------------------------------------------

namespace {

// SimpleExamMessages' update, then its timer's count: one call each a step.
struct ExamMessageState {
    int state = 0, timer = -1;
    ee::F fade;
    bool held = false, done = false;
    void step(bool stay) {
        const ee::F k = ee::F::raw(ConceptExamMessage::kFadeStepBits), one(1.0f), zero(0.0f);
        switch (state) {
        case 0: // started: the fade from 0, and on into state 1 in the same step
            state = 1;
            fade = zero;
            [[fallthrough]];
        case 1:
            fade += k;
            if (fade >= one) timer = ConceptExamMessage::kHold, state = 2;
            break;
        case 2:
            if (timer > 0) break;
            fade = one;
            if (stay) held = true; // (state 2 again every step)
            else state = 3;
            break;
        case 3:
            fade -= k;
            if (fade < zero) done = true, timer = 120, state = 4; // (the timer: Geneva Europe 100, nothing reads it)
            break;
        default: break;
        }
        if (timer >= 0) --timer;
    }
};

} // namespace

ConceptExamMessage::Look ConceptExamMessage::at(int step, bool stay) {
    Look l;
    if (step < start_step()) return l;
    ExamMessageState m;
    for (int i = start_step(); i < step && !m.done && !m.held; ++i) m.step(stay); // (held: nothing changes after)
    if (m.done) return l;
    l.shown = true;
    l.held = m.held;
    l.fade = m.fade.host();
    return l;
}

int ConceptExamMessage::fade_in_steps() {
    static const int n = [] {
        ExamMessageState m;
        int i = 0;
        while (m.state < 2) m.step(false), ++i;
        return i;
    }();
    return n;
}

int ConceptExamMessage::fade_out_steps() {
    static const int n = [] {
        ExamMessageState m;
        m.state = 3;
        m.fade = ee::F(1.0f);
        int i = 0;
        while (!m.done) m.step(false), ++i;
        return i;
    }();
    return n;
}

int ConceptExamMessage::alpha128(float fade) {
    // EE: fade x 128 (exact, a power of two), converted toward zero, the low byte.
    return int(std::trunc(double(fade) * 128.0)) & 0xFF;
}

int ConceptExamMessage::split(float fade) {
    return int((1.0 - double(fade)) * 30.0); // (a double, converted toward zero)
}

SDL_FRect ConceptExamMessage::text_frame(const SDL_FRect& dst, bool wide) {
    if (!wide) return dst;
    const float w = dst.h * 4.0f / 3.0f;
    return {dst.x + (dst.w - w) / 2, dst.y, w, dst.h};
}

void ConceptExamMessage::draw(SDL_Renderer* r, text::GameFonts& fonts, const Look& look, const std::string& msg,
                              const SDL_FRect& dst, bool wide) {
    if (!look.shown) return;
    const int a = alpha128(look.fade);
    // The wash subtracted from the frame (blend 0x42, as GT3's licence FAIL); wide: the original's -107 for 855, the
    // whole 16:9 screen. (An alpha above 0x80, the fade-in's last step, is drawn full.)
    subtract_wash(r, dst, 160, 160, 255, a >> 1);
    // Wide: the original's 0.75 x scale on its stretched 16:9 picture is the frame's own 4:3 shape on ours.
    Frame f{text_frame(dst, wide)};
    const SDL_Color c{160, 192, 64, alpha_u8(a)};
    const int s = split(look.fade);
    text(r, fonts, f, 320, float(224 + s), msg, "sw_20", 1.5f, 1.5f, c, text::HAlign::Center, text::VAlign::Middle,
         kGameText);
    if (s != 0)
        text(r, fonts, f, 320, float(224 - s), msg, "sw_20", 1.5f, 1.5f, c, text::HAlign::Center,
             text::VAlign::Middle, kGameText);
}

// --- QuickMenu -------------------------------------------------------------------

QmAction quick_menu_action(std::string_view a) {
    static const struct {
        const char* name;
        QmAction action;
    } kActions[] = {
        {"qm_start", QmAction::Start},           {"qm_try_again", QmAction::Start},
        {"qm_free_run", QmAction::FreeRun},      {"qm_replay", QmAction::Replay},
        {"qm_demo", QmAction::Demo},             {"qm_save_replay", QmAction::SaveReplay},
        {"qm_save_ghost", QmAction::SaveGhost},  {"qm_load_ghost", QmAction::LoadGhost},
        {"qm_records", QmAction::Records},       {"qm_logger", QmAction::Logger},
        {"qm_option", QmAction::Option},         {"qm_setting", QmAction::Setting},
        {"qm_next_session", QmAction::NextSession}, {"qm_save_game", QmAction::SaveGame},
        {"qm_exit", QmAction::Exit},             {"qm_yes", QmAction::Yes},
        {"qm_no", QmAction::No},
    };
    for (const auto& k : kActions)
        if (a == k.name) return k.action;
    return QmAction::None;
}

QuickMenu::QuickMenu() = default;
QuickMenu::~QuickMenu() = default;

bool QuickMenu::load(const Vfs& vfs, SDL_Renderer* r, text::GameFonts& fonts, const std::string& pmb,
                     const std::string& lang) {
    return load(menu::flow::vfs_reader(vfs), r, fonts, pmb, lang);
}

bool QuickMenu::load(const menu::flow::FileReader& read, SDL_Renderer* r, text::GameFonts& fonts,
                     const std::string& pmb, const std::string& lang) {
    ctl_.reset();
    set_.reset();
    texts_.clear();
    class_texts_.clear();
    inset_.reset();
    inset_renderer_.reset();
    sounds_.clear();
    ignore_ = 0xFFFF;
    acc_ = 0;
    // The root page's layout number is 1: "qm_arc_result1" -> "qm_arc_result",
    // "qm_gt_mt_4001" -> "qm_gt_mt_400" (the set name may end in digits itself).
    std::string set = pmb.substr(0, pmb.find('.'));
    if (!set.empty() && set.back() == '1') set.pop_back();
    set_name_ = set;
    try {
        set_ = std::make_unique<menu::flow::MenuSet>(read, set, lang);
    } catch (const std::exception& e) {
        LOG_WARN("Quick menu %s: %s", pmb.c_str(), e.what());
        return false;
    }
    ctl_ = std::make_unique<menu::flow::MenuController>(*set_);
    // The root page's items by name (menus §11); dialog pages have no rule.
    items_->reset();
    ctl_->enabled = [items = items_](const std::string& page, const menu::MblItem& it) {
        return page != "root" || !*items || (*items)->enabled(it.name);
    };
    if (!ctl_->open("root")) {
        ctl_.reset();
        set_.reset();
        return false;
    }
    renderer_ = std::make_unique<menu::MenuRenderer>(r);
    fonts_ = fonts.loaded() ? &fonts : nullptr;
    if (fonts_) renderer_->set_text_drawer(menu::make_game_font_drawer(fonts));
    return true;
}

bool QuickMenu::add_page_layout(const Vfs& vfs, SDL_Renderer* r, const std::string& mbl_page, const std::string& lang) {
    if (!set_) return false;
    const menu::MblFile& mbl = set_->flow();
    int mp = mbl.find_page(mbl_page);
    if (mp < 0 || !mbl.pages[size_t(mp)].unk40) return false;
    std::string path = "menu/" + lang + "/" + set_name_ + std::to_string(mbl.pages[size_t(mp)].unk40) + ".pmb";
    try {
        inset_ = menu::MenuScene::load(vfs, path);
    } catch (const std::exception& e) {
        LOG_WARN("Quick menu %s: %s", path.c_str(), e.what());
        return false;
    }
    inset_renderer_ = std::make_unique<menu::MenuRenderer>(r);
    inset_renderer_->set_scene(&*inset_);
    if (fonts_) inset_renderer_->set_text_drawer(menu::make_game_font_drawer(*fonts_)); // (a Concept briefing's text line)
    inset_age_ = 0;
    return true;
}

void QuickMenu::reopen_root(const std::string& focus_item) {
    if (!ctl_) return;
    ctl_->open("root");
    if (!focus_item.empty()) ctl_->set_focus(focus_item);
}

// The page's EXIT item (action qm_exit) as a choice (a menu ended without a choice reports
// Exit, whether the page has the item or not).
QuickMenu::Choice QuickMenu::exit_choice(const std::string& page_name) const {
    const menu::MblFile& mbl = set_->flow();
    if (int mp = mbl.find_page(page_name); mp >= 0)
        for (const menu::MblItem& it : mbl.pages[size_t(mp)].items)
            if (quick_menu_action(it.action) == QmAction::Exit) return {it.name, page_name, it.action};
    return {"exit", page_name, "qm_exit"};
}

QuickMenu::Choice QuickMenu::tick(u16 held) {
    Choice out;
    if (!ctl_) return out;
    ignore_ &= held; // a key held from before the menu opened counts once released
    ctl_->tick(menu::flow::MenuKeys(held & ~ignore_));
    for (std::string& s : ctl_->take_sounds()) sounds_.push_back(std::move(s));
    for (const menu::flow::MenuEvent& e : ctl_->take_events()) {
        using K = menu::flow::MenuEvent::Kind;
        if (e.kind == K::Finish && !e.item.empty()) {
            out = {e.item, e.page, e.action};
            // The menu stays up behind whatever the item opens (panels, toasts); a page
            // change (start, replay, exit) replaces it anyway.
            reopen_root(e.page == "root" ? e.item : std::string());
        } else if (e.kind == K::Action && e.page != "root" && !e.item.empty()) {
            out = {e.item, e.page, e.action}; // dialog yes / no (kind 3 closes the popup)
        } else if (e.kind == K::Exit) {
            // Triangle / Square on a page that allows it (flag 0x100: every race quick menu's
            // root but the championship ones): the menu ends at once, as EXIT (menus §11).
            out = exit_choice(e.page);
        }
    }
    return out;
}

QuickMenu::Choice QuickMenu::update(u16 held, double dt) {
    Choice out;
    acc_ += dt;
    int n = 0;
    while (acc_ >= 1.0 / 60.0 && n < 8) {
        acc_ -= 1.0 / 60.0;
        ++n;
        ++inset_age_;
        Choice c = tick(held);
        if (!c.empty() && out.empty()) out = c;
        if (!out.empty()) break; // the caller acts on it before the next frame
    }
    if (n >= 8) acc_ = 0;
    return out;
}

std::vector<std::string> QuickMenu::take_sounds() { return std::exchange(sounds_, {}); }

bool QuickMenu::tap(float x, float y) { return ctl_ && ctl_->tap(x, y); }
bool QuickMenu::hover(float x, float y) { return ctl_ && ctl_->hover(x, y); }

const std::string& QuickMenu::focused() const {
    static const std::string none;
    if (!ctl_ || !ctl_->has_page()) return none;
    const menu::flow::MenuController::ItemState* s = ctl_->focused();
    return s && s->flow ? s->flow->name : none;
}

bool QuickMenu::focus(const std::string& item) { return ctl_ && ctl_->set_focus(item); }

bool QuickMenu::item_enabled(const std::string& item) const {
    return page() != "root" || !*items_ || (*items_)->enabled(item);
}

bool QuickMenu::open_page(const std::string& name) {
    if (!ctl_) return false;
    if (name == "root") {
        std::string f = ctl_->depth() == 0 ? focused() : std::string();
        if (ctl_->depth() > 0 || !ctl_->has_page()) reopen_root(f);
        return true;
    }
    if (!set_->page(name)) return false;
    return ctl_->popup(name);
}

bool QuickMenu::on_root() const { return !ctl_ || ctl_->depth() == 0; }

const std::string& QuickMenu::page() const {
    static const std::string none;
    return ctl_ && ctl_->has_page() ? ctl_->page_name() : none;
}

bool QuickMenu::busy() const { return ctl_ && ctl_->busy(); }

std::string QuickMenu::link(const std::string& item) const {
    if (!set_) return {};
    const menu::MblFile& mbl = set_->flow();
    int mp = mbl.find_page(page());
    if (mp < 0) return {};
    for (const menu::MblItem& it : mbl.pages[size_t(mp)].items)
        if (it.name == item) return it.link;
    return {};
}

std::string QuickMenu::action(const std::string& item) const {
    if (!set_) return {};
    const menu::MblFile& mbl = set_->flow();
    int mp = mbl.find_page(page());
    if (mp < 0) return {};
    for (const menu::MblItem& it : mbl.pages[size_t(mp)].items)
        if (it.name == item) return it.action;
    return {};
}

QmColumn quick_menu_column(const menu::Element& e, int& row) {
    auto numbered = [&row](const std::string& s, const char* prefix) {
        const size_t n = std::strlen(prefix);
        if (s.size() <= n || s.compare(0, n, prefix) != 0 || !std::isdigit(static_cast<unsigned char>(s[n]))) return false;
        row = std::atoi(s.c_str() + n) - 1;
        return row >= 0;
    };
    if (e.widget_class) {
        const std::string& c = *e.widget_class;
        if (numbered(c, "qm_list_car_name")) return QmColumn::Name;
        if (numbered(c, "qm_list_time")) return QmColumn::Time;
        if (numbered(c, "qm_pt")) return QmColumn::Points;
    }
    const std::string& n = e.name;
    if (n.size() > 6 && n.compare(0, 4, "rank") == 0) {
        const size_t us = n.find('_');
        row = std::atoi(n.c_str() + 4) - 1;
        if (us == std::string::npos || row < 0) return QmColumn::None;
        const std::string kind = n.substr(us);
        if (kind == "_name") return QmColumn::Name;
        if (kind == "_time") return QmColumn::Time;
    }
    return QmColumn::None;
}

std::vector<ResultRow> result_menu_list(ResultList kind, bool finished, std::vector<ResultRow> finish,
                                        const std::optional<std::vector<ResultRow>>& grid) {
    if (finished) return finish;
    if (kind == ResultList::Championship && grid) return *grid;
    if (kind == ResultList::GtRace)
        for (ResultRow& r : finish) {
            r.name = "---";
            r.time = kNoTimeText;
            r.player = false;
        }
    return finish;
}

bool practice_regrids(std::span<const u32> best) {
    return !best.empty() && best[0] < kPracticeNoTime; // (0x12E968, 0x133B40: a time below GT3's "no time")
}

std::vector<int> practice_grid(std::span<const u32> best) {
    const size_t n = best.size();
    std::vector<int> count(n, 0), slot(n, 0);
    for (size_t i = 0; i < n; ++i)
        for (size_t j = i + 1; j < n; ++j)
            if (best[i] != best[j]) ++count[best[j] < best[i] ? i : j];
    std::vector<bool> taken(n, false);
    for (size_t k = 0; k < n; ++k) {
        int s = count[k];
        while (taken[size_t(s)]) ++s;
        slot[k] = s;
        taken[size_t(s)] = true;
    }
    return slot;
}

void practice_list_times(std::vector<ResultRow>& rows, std::span<const u32> best) {
    for (ResultRow& r : rows) {
        const size_t e = size_t(r.car + 1); // the entry: 0 the player, k opponent k - 1
        r.time = menu_time_text(r.car >= -1 && e < best.size() ? best[e] : kPracticeNoTime); // (fn_0023B930)
    }
}

void QuickMenu::draw(SDL_Renderer*, const SDL_FRect& dst) {
    if (!ctl_ || !renderer_) return;
    std::vector<menu::ElementDraw> list = ctl_->draw_list();
    // Code-filled widgets: named texts, class texts, then the list (quick_menu_column).
    // The layouts list six rows with their places ("no1" .. "no6"), GT3's whole field. In a bigger one the sixth is the player's
    // when they are further down, with their place.
    size_t last = size_t(kQuickMenuRows) - 1;
    if (rows_.size() > size_t(kQuickMenuRows)) {
        const auto mine = std::find_if(rows_.begin(), rows_.end(), [](const ResultRow& w) { return w.player; });
        const bool placed = std::any_of(list.begin(), list.end(), [](const menu::ElementDraw& d) {
            return d.element && d.element->name == "no6" && (d.element->type & menu::Element::kText);
        });
        if (mine != rows_.end() && placed) last = std::max(last, size_t(mine - rows_.begin()));
    }
    for (menu::ElementDraw& d : list) {
        if (!d.element || d.kind != menu::ElementDraw::Kind::Element) continue;
        const std::string& n = d.element->name;
        if (last >= size_t(kQuickMenuRows) && n == "no6" && (d.element->type & menu::Element::kText)) {
            d.text = std::make_shared<const std::string>(std::to_string(last + 1));
            continue;
        }
        if (auto it = texts_.find(n); it != texts_.end()) {
            d.text = std::make_shared<const std::string>(it->second);
            continue;
        }
        if (d.element->widget_class && (d.element->type & menu::Element::kText))
            if (auto it = class_texts_.find(*d.element->widget_class); it != class_texts_.end()) {
                d.text = std::make_shared<const std::string>(it->second);
                continue;
            }
        int i = -1;
        const QmColumn col = quick_menu_column(*d.element, i);
        if (col == QmColumn::None) continue;
        const size_t at = i == kQuickMenuRows - 1 ? last : size_t(i);
        const ResultRow* r = at < rows_.size() ? &rows_[at] : nullptr;
        d.text = std::make_shared<const std::string>(!r                      ? std::string()
                                                     : col == QmColumn::Name ? r->name
                                                     : col == QmColumn::Time ? r->time
                                                                             : r->points);
        // The player's row in orange (all three setters: 0x800080FF when the entry's flag
        // +0x10 is set; reference captures: about (255, 116, 0)).
        if (r && r->player) {
            d.has_text_color = true;
            d.text_color = {1.0f, 116.0f / 255.0f, 0.0f, 1.0f};
        }
    }
    menu::apply_text_inset(list);
    menu::RenderOptions ro{false, false, true, true};
    renderer_->draw_elements(list, ro, dst);
    if (inset_ && on_root() && !inset_->file().pages.empty()) {
        menu::SceneOptions io;
        io.show_items = false;
        // Its texts with their style's effects from the page's start (a Concept briefing's tips line is a marquee).
        std::vector<menu::ElementDraw> parts;
        for (const menu::DrawItem& it : inset_->draw_list(0, io)) {
            menu::ElementDraw d;
            d.scene = &*inset_;
            d.element = it.element;
            d.widget = it.widget;
            if (it.element && it.element->text) menu::flow::text_effects(d, *it.element, inset_age_);
            parts.push_back(d);
        }
        inset_renderer_->draw_elements(parts, ro, dst);
    }
}

} // namespace gt3r::race
