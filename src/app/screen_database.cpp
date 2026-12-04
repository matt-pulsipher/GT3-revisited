// Car database browser: GT3's car catalogue (the disc region's database/paramdb*.db), laid out as
// GT4 Revisited's: the cars in a list (by maker, name, power, price or year), and the chosen car's
// details in tabs (specifications, power and torque, the tune shop's parts, the GT Mode events it
// may enter), with the car turning in the arcade showroom. Pad, keyboard, mouse and touch: up and
// down choose a car, left and right (L1 / R1 with the details in front) turn the tab, Cross moves
// into the details to scroll them, Square changes the order, Triangle goes back. The car's buttons
// above the tabs, each with its pad button: Start exports the car as a mod for the player's other
// discs (game/data/car_export.h), Select puts its stock wheels into this disc's wheel shop or takes
// them out (game/data/wheel_export.h); above the list, R2 exports every car. Every button is a
// button to click or tap too (finger-sized on touch screens); nothing needs a right click.

#include "app/app.h"
#include "app/gt_mode_titles.h"
#include "app/menu_widgets.h"
#include "app/online_pickers.h"
#include "app/screen_registry.h"
#include "formats/text/charset.h"
#include "game/data/car_database.h"
#include "game/data/car_export.h"
#include "game/data/wheel_export.h"
#include "game/gt_mode.h"
#include "menu/flow/menu_set.h"
#include "vfs/vfs.h"

#include <SDL3/SDL_render.h>

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <map>
#include <memory>

namespace gt3r {

namespace {

using data::CarDatabase;
using data::TableId;

std::string fmt(const char* f, ...)
#if defined(__MINGW32__)
    __attribute__((format(gnu_printf, 1, 2)))
#elif defined(__GNUC__) || defined(__clang__)
    __attribute__((format(printf, 1, 2)))
#endif
    ;
std::string fmt(const char* f, ...) {
    char buf[256];
    va_list ap;
    va_start(ap, f);
    std::vsnprintf(buf, sizeof(buf), f, ap);
    va_end(ap);
    return buf;
}

enum Hit { kCarRow = 1, kTab, kSort, kPanel, kList, kExportCar, kExportAll, kWheels, kBack };

class DatabaseScreen : public Screen {
public:
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e); }
    bool clickable(float x, float y) const override { return hits_.at(x, y) != nullptr; }

    void update(App& app, double) override {
        if (!loaded_) load(app);
        touch_ = app.touch_ui();
        const MenuInput& m = app.menu();
        if (handle_pointer(app, pointer_.take())) return;
        if (!gt_ || order_.empty()) {
            if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) app.pop();
            return;
        }
        if (in_panel_) {
            if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle) || m.pressed(PadButton::Cross)) in_panel_ = false;
            if (const int v = m.vertical()) scroll_panel(float(v) * 3);
            if (m.pressed(PadButton::R1) || m.horizontal() > 0) turn_tab(1);
            if (m.pressed(PadButton::L1) || m.horizontal() < 0) turn_tab(-1);
            return;
        }
        if (m.pressed(PadButton::Triangle)) return app.pop();
        if (m.pressed(PadButton::Cross)) in_panel_ = true;
        if (m.pressed(PadButton::Square)) next_sort();
        if (m.pressed(PadButton::Start)) act(app, kExportCar);
        if (m.pressed(PadButton::Select)) act(app, kWheels);
        if (m.pressed(PadButton::R2)) act(app, kExportAll);
        const int n = int(order_.size());
        int step = m.vertical();
        if (m.pressed(PadButton::R1)) step = 10;
        if (m.pressed(PadButton::L1)) step = -10;
        if (step) choose(std::clamp(sel_ + step, 0, n - 1), true);
        if (const int h = m.horizontal()) turn_tab(h);
    }

    void render(App& app, Ui& ui) override {
        hits_.clear();
        const std::string hint = gt_ ? fmt("%zu cars", order_.size()) : std::string();
        header(ui, "CAR DATABASE", status_.empty() ? hint : status_, status_bad_); // (an action's outcome, until another car is chosen)
        if (!gt_ || order_.empty()) {
            ui.text_center(150, !error_.empty() ? error_ : "This disc has no cars.", colors::kBad);
            ui.footer("{Triangle}: back");
            return;
        }
        render_list(ui);
        render_panel(app, ui);
        // (the buttons show their own pad buttons)
        ui.footer(in_panel_ ? "{Up/Down}: scroll  {Left/Right}: tab  {Triangle}: back to the list"
                            : "{Up/Down}: car  {L1}/{R1}: 10 cars  {Left/Right}: tab  {Cross}: scroll the details  "
                              "{Square}: order  {Triangle}: back");
    }

private:
    std::unique_ptr<game::GtMode> gt_;
    text::JisTable jis_;
    std::vector<size_t> order_;
    std::vector<std::string> names_, makers_;
    std::string error_, status_;
    bool status_bad_ = false, loaded_ = false, in_panel_ = false;
    int sel_ = 0, first_ = 0;
    enum class Sort { Maker, Name, Power, Price, Year, Count };
    Sort sort_ = Sort::Maker;
    enum Tab { kSpecs, kCurve, kParts, kEvents, kTabs };
    int tab_ = kSpecs;
    float panel_top_ = 0, panel_height_ = 0; // the details' scroll and how tall they are
    float drag_from_ = -1, drag_list_first_ = 0, panel_drag_top_ = 0;
    int drag_area_ = 0;
    HitList hits_;
    PointerInput pointer_;
    bool touch_ = false; // finger-sized rows and buttons (App::touch_ui)
    PickerArt art_;
    CarTurntable turntable_;
    std::map<std::string, std::string> titles_; // GT Mode's series titles (game_menu_titles)
    std::vector<const game::RaceSeries*> series_;

    static constexpr float kListX = 6, kListW = 232;
    static constexpr float kPanelX = 246, kPanelY = 24;
    static constexpr float kBodyY = 124;  // the details' top
    static constexpr float kBottom = 340; // above the footer

    const CarDatabase& db() const { return gt_->db(); }
    float button_h() const { return touch_ ? 20 : 15; }
    float list_y() const { return 23 + button_h() + 2; }
    float row_h() const { return touch_ ? 22 : 15; }
    int shown_rows() const { return int((kBottom - list_y()) / row_h()); }
    const data::Car& car_at(int i) const { return db().cars()[order_[size_t(i)]]; }
    const std::string& name_at(int i) const { return names_[order_[size_t(i)]]; }
    const std::string& maker_at(int i) const { return makers_[order_[size_t(i)]]; }

    void load(App& app) {
        loaded_ = true;
        if (!app.vfs()) {
            error_ = "No disc loaded";
            return;
        }
        if (auto jis = app.vfs()->read("font/jis2uni.dat")) {
            try {
                jis_ = text::JisTable::parse(*jis);
            } catch (const std::exception&) {
            }
        }
        // The GT Mode data (the region's database and game config): prices and the events' rules as
        // the game has them, through the same rules as the dealers and races (GtMode).
        auto data = std::make_shared<game::GtData>();
        if (!data->load(menu::flow::vfs_reader(*app.vfs()))) {
            error_ = data->error();
            return;
        }
        gt_ = std::make_unique<game::GtMode>(data);
        titles_ = game_menu_titles(*app.vfs(), app.language());
        series_ = ordered_series(*app.vfs(), data->catalog);
        // (in the leagues' order: Beginner, Amateur, Professional, Rally, Endurance)
        auto league_rank = [](const game::RaceSeries* s) {
            for (size_t i = 0; i < std::size(kLeagues); ++i)
                if (s->tier == kLeagues[i].tier) return int(i);
            return int(std::size(kLeagues));
        };
        std::stable_sort(series_.begin(), series_.end(),
                         [&](const game::RaceSeries* a, const game::RaceSeries* b) { return league_rank(a) < league_rank(b); });
        for (size_t i = 0; i < db().cars().size(); ++i) {
            const data::Car& c = db().cars()[i];
            names_.push_back(ascii(c.latin_name)); // (this screen's font has no kana)
            makers_.push_back(ascii(c.maker));
            if (c.label.rfind("sample", 0) != 0) order_.push_back(i); // (no placeholder rows)
        }
        sort();
        choose(0, true); // (the list's first car)
    }

    // Game text (ASCII + EUC-JP) -> printable ASCII for the UI font.
    std::string ascii(const std::string& s) const {
        std::u32string u = text::decode_game_text(ByteSpan(reinterpret_cast<const u8*>(s.data()), s.size()),
                                                  jis_.empty() ? nullptr : &jis_);
        std::string out;
        for (char32_t c : u) {
            if (c >= 0x20 && c < 0x7F) out += char(c);
            else if (c >= 0xFF01 && c <= 0xFF5E) out += char(c - 0xFEE0);
            else if (c == 0x30FB || c == 0x2010 || c == 0x2212 || c == 0x2015) out += '-';
            else if (c == 0x3000) out += ' ';
            else out += '?';
        }
        while (!out.empty() && out.back() == ' ') out.pop_back();
        return out;
    }

    // --- The list ---------------------------------------------------------------------------------

    u16 power_of(const data::Car& c) const {
        auto e = db().engine(c.parts[6]);
        return e ? e->power_ps : 0;
    }
    static const char* sort_name(Sort s) {
        static const char* const kNames[] = {"maker", "name", "power", "price", "year"};
        return kNames[int(s)];
    }
    void next_sort() {
        sort_ = Sort((int(sort_) + 1) % int(Sort::Count));
        sort();
    }
    void sort() {
        const size_t keep = order_.empty() ? 0 : order_[size_t(std::clamp(sel_, 0, int(order_.size()) - 1))];
        std::stable_sort(order_.begin(), order_.end(), [&](size_t a, size_t b) {
            const data::Car& x = db().cars()[a];
            const data::Car& y = db().cars()[b];
            switch (sort_) {
            case Sort::Power: if (power_of(x) != power_of(y)) return power_of(x) > power_of(y); break;
            case Sort::Price: if (gt_->car_price(x.label) != gt_->car_price(y.label)) return gt_->car_price(x.label) > gt_->car_price(y.label); break;
            case Sort::Year: if (x.year != y.year) return x.year < y.year; break;
            case Sort::Maker: if (makers_[a] != makers_[b]) return makers_[a] < makers_[b]; break;
            default: break;
            }
            return names_[a] < names_[b];
        });
        int at = 0;
        for (size_t i = 0; i < order_.size(); ++i)
            if (order_[i] == keep) at = int(i);
        sel_ = -1;
        choose(at, true);
    }
    void choose(int i, bool keep_in_view) {
        if (i != sel_) panel_top_ = 0, status_.clear();
        sel_ = std::clamp(i, 0, std::max(0, int(order_.size()) - 1));
        if (keep_in_view) {
            const int shown = shown_rows();
            if (sel_ < first_) first_ = sel_;
            if (sel_ >= first_ + shown) first_ = sel_ - shown + 1;
        }
        first_ = std::clamp(first_, 0, std::max(0, int(order_.size()) - shown_rows()));
    }
    void turn_tab(int d) {
        tab_ = ((tab_ + d) % kTabs + kTabs) % kTabs;
        panel_top_ = 0;
    }
    void scroll_panel(float lines) {
        const float room = kBottom - kBodyY;
        panel_top_ = std::clamp(panel_top_ + lines * 12, 0.0f, std::max(0.0f, panel_height_ - room));
    }

    // The mouse and fingers. True when the page was left.
    bool handle_pointer(App& app, const std::vector<PointerInput::Action>& pointer) {
        using K = PointerInput::Action::Kind;
        for (const PointerInput::Action& a : pointer) {
            if (a.kind == K::Back) {
                if (in_panel_) in_panel_ = false;
                else return app.pop(), true;
                continue;
            }
            const bool drag = a.kind == K::Drag || a.kind == K::DragEnd;
            const HitArea* h = hits_.at(drag ? a.sx : a.x, drag ? a.sy : a.y);
            if (h && h->id == kBack && a.kind == K::Click) return app.pop(), true;
            if (!gt_ || order_.empty()) continue;
            if (a.kind == K::Wheel) {
                if (h && h->id == kPanel) scroll_panel(-a.wheel * 3);
                else first_ = std::clamp(first_ - int(std::lround(a.wheel * 3)), 0, std::max(0, int(order_.size()) - shown_rows()));
                continue;
            }
            if (drag) { // a finger's (or a held button's) drag scrolls what it started on
                if (!h) continue;
                if (drag_from_ < 0) drag_from_ = a.sy, drag_area_ = h->id, drag_list_first_ = float(first_), panel_drag_top_ = panel_top_;
                const float dy = a.y - drag_from_;
                if (drag_area_ == kPanel)
                    panel_top_ = std::clamp(panel_drag_top_ - dy, 0.0f, std::max(0.0f, panel_height_ - (kBottom - kBodyY)));
                else if (drag_area_ == kCarRow || drag_area_ == kList)
                    first_ = std::clamp(int(std::lround(drag_list_first_ - dy / row_h())), 0, std::max(0, int(order_.size()) - shown_rows()));
                if (a.kind == K::DragEnd) drag_from_ = -1;
                continue;
            }
            if (a.kind != K::Click || !h) continue;
            switch (h->id) {
            case kCarRow: choose(h->arg, false), in_panel_ = false; break;
            case kTab: tab_ = h->arg, panel_top_ = 0; break;
            case kSort: next_sort(); break;
            case kExportCar:
            case kExportAll:
            case kWheels: act(app, h->id); break;
            default: break;
            }
        }
        return false;
    }

    // The page's header: "< Back" at its left, then the title, and the hint (or an action's outcome) at the right.
    void header(Ui& ui, std::string_view title, const std::string& hint, bool bad) {
        const UiRect& S = ui.safe();
        ui.fill(0, 0, ui.width(), 20, colors::kPanel);
        const UiRect b{S.x + 4, 2, std::max(ui.touch() ? 72.0f : 64.0f, ui.tab_width("< Back")), 16};
        float mx = 0, my = 0;
        ui.button(b, "< Back", pointer_.hover_pos(mx, my) && b.contains(mx, my), false);
        hits_.add(b, kBack);
        const float tx = b.right() + 10;
        ui.text(tx, 6, title, colors::kAccent);
        const float room = S.right() - 8 - (tx + Ui::text_width(title) + 16);
        if (room > 16) ui.text_right(S.right() - 8, 6, Ui::elide(hint, room), bad ? colors::kBad : status_.empty() ? colors::kDim : colors::kGood);
    }

    void render_list(Ui& ui) {
        // The order and the export of every car, as buttons.
        const float bh = button_h();
        const std::string label = std::string("Order: ") + sort_name(sort_);
        const UiRect b{kListX, 23, std::max(96.0f, ui.tab_width(label)), bh};
        ui.button(b, label, false, false);
        hits_.add(b, kSort);
        const char* all = "{R2} Export all";
        const UiRect e{b.x + b.w + 6, 23, std::max(60.0f, ui.tab_width(all)), bh};
        ui.button(e, all, false, false);
        hits_.add(e, kExportAll);
        const int n = int(order_.size()), shown = shown_rows();
        const float rh = row_h(), ly = list_y();
        hits_.add({kListX, ly, kListW, float(shown) * rh}, kList);
        for (int i = 0; i < shown && first_ + i < n; ++i) {
            const int idx = first_ + i;
            const data::Car& c = car_at(idx);
            const float y = ly + float(i) * rh;
            const bool on = idx == sel_;
            if (on) {
                ui.fill_round(kListX, y, kListW, rh - 1, 3, in_panel_ ? colors::kPanel : colors::kHighlight);
            }
            std::string right;
            switch (sort_) {
            case Sort::Power: right = power_of(c) ? fmt("%u PS", power_of(c)) : "--"; break;
            case Sort::Price: right = gt_->car_flags(c.label) & 1 ? "not sold" : game::format_credits(gt_->car_price(c.label)) + " Cr"; break;
            case Sort::Year: right = c.year > 0 ? std::to_string(c.year) : "--"; break;
            default: right = maker_at(idx); break;
            }
            const float rw = std::min(80.0f, Ui::text_width(right));
            ui.text_right(kListX + kListW - 4, y + (rh - 1 - Ui::kChar) / 2, Ui::clip(right, 80), colors::kDim);
            ui.text(kListX + 4, y + (rh - 1 - Ui::kChar) / 2, Ui::clip(name_at(idx), kListW - rw - 14), on ? colors::kAccent : colors::kText);
            hits_.add({kListX, y, kListW, rh}, kCarRow, idx);
        }
        if (n > shown) ui.scrollbar({kListX, ly, kListW + 4, float(shown) * rh}, float(n) * rh, float(first_) * rh);
    }

    // --- The car's actions ------------------------------------------------------------------------

    // A disc car (a mod car is not exported again).
    bool can_export_car() const { return gt_ && !order_.empty() && !db().mod_car(car_at(sel_).label); }

    // A car's stock wheels at this disc's wheel shop (game/data/wheel_export.h): its rim (empty: none
    // to sell: a mod car, or a car the disc has no rim of), whether the wheels mod sells it, and
    // whether that mod is on.
    struct StockWheels {
        std::string rim;
        bool exported = false, on = true;
    };
    std::map<std::string, StockWheels> wheels_; // by car (forgotten when the mods change)
    const StockWheels& stock_wheels(App& app, const data::Car& c) {
        auto it = wheels_.find(c.label);
        if (it == wheels_.end()) it = wheels_.emplace(c.label, read_stock_wheels(app, c)).first;
        return it->second;
    }
    StockWheels read_stock_wheels(App& app, const data::Car& c) const {
        StockWheels w;
        if (!app.vfs() || db().mod_car(c.label)) return w;
        const std::string rim = db().model_of(c);
        if (rim.empty() || !data::can_export_stock_wheel(*app.vfs(), rim)) return w;
        w.rim = rim;
        const std::string mod = data::stock_wheels_mod_id(app.vfs()->disc_key());
        w.exported = data::stock_wheel_exported(app.mods_dir() + "/" + mod, rim);
        for (const ModInfo& m : app.vfs()->mods())
            if (m.id == mod) w.on = m.active();
        return w;
    }

    // A button's (or its pad button's) action on the chosen car, or on every car.
    void act(App& app, int id) {
        if (!gt_ || order_.empty()) return;
        switch (id) {
        case kExportCar:
            if (can_export_car()) export_cars(app, {car_at(sel_).label});
            break;
        case kExportAll: {
            std::vector<std::string> all;
            for (size_t i : order_)
                if (!db().mod_car(db().cars()[i].label)) all.push_back(db().cars()[i].label);
            export_cars(app, all);
            break;
        }
        case kWheels: toggle_stock_wheels(app, car_at(sel_)); break;
        default: break;
        }
    }

    // Writes cars as a mod (game/data/car_export.h) into the mods folder: mods/cars_<disc>/, for the player's other
    // discs (it stays off on this one).
    void export_cars(App& app, const std::vector<std::string>& labels) {
        const std::string key = app.vfs()->disc_key();
        const std::string mod = data::export_mod_id(key);
        const auto read = menu::flow::vfs_reader(*app.vfs());
        size_t done = 0;
        std::string err;
        for (const std::string& l : labels) {
            if (db().mod_car(l)) {
                err = "a mod car can't be exported";
                continue;
            }
            if (data::export_car(db(), read, l, app.mods_dir() + "/" + mod, key, source_name(app), &err)) ++done;
        }
        status_bad_ = done < labels.size();
        status_ = status_bad_ ? "Export failed: " + err
                  : done == 1 ? "Exported to mods/" + mod + " (for your other discs)"
                              : fmt("%zu cars exported to mods/%s", done, mod.c_str());
        app.rescan_mods();
        wheels_.clear();
    }

    std::string source_name(App& app) const {
        const Disc* d = app.disc();
        return d && !d->info().description.empty() ? d->info().description : d ? d->info().serial : app.vfs()->disc_key();
    }
    std::string car_name(const data::Car& c) const { return text::game_text_to_utf8(c.latin_name, jis_.empty() ? nullptr : &jis_); }
    // The wheel shop maker a car's stock wheels are sold under: its maker, else (a car with none, "-") its name.
    std::string wheel_maker(const data::Car& c) const {
        const std::string maker = text::game_text_to_utf8(c.maker, jis_.empty() ? nullptr : &jis_);
        return wheel_brand_key(maker).empty() ? car_name(c) : maker;
    }

    // Puts the car's stock wheels into the wheel shop (mods/wheels_<disc>/, on for this disc), or takes them out.
    void toggle_stock_wheels(App& app, const data::Car& c) {
        const StockWheels w = stock_wheels(app, c);
        if (w.rim.empty()) return;
        const std::string key = app.vfs()->disc_key(), mod = data::stock_wheels_mod_id(key);
        const std::string dir = app.mods_dir() + "/" + mod;
        std::string err;
        if (w.exported) {
            status_bad_ = !data::remove_stock_wheel(dir, w.rim, &err);
            status_ = status_bad_ ? "Could not remove them: " + err : "Stock wheels removed from the wheel shop";
        } else {
            status_bad_ = !data::export_stock_wheel(dir, key, source_name(app), w.rim, wheel_maker(c), car_name(c), &err);
            status_ = status_bad_ ? "Could not add them: " + err : "Stock wheels sold at the wheel shop (" + wheel_maker(c) + ")";
        }
        app.rescan_mods();
        wheels_.clear();
        if (!status_bad_ && !w.exported && !stock_wheels(app, c).on) status_ += "; turn on " + mod + " in Mods";
    }

    // --- The details ------------------------------------------------------------------------------

    void render_panel(App& app, Ui& ui) {
        const data::Car& c = car_at(sel_);
        const CarDatabase::Summary s = db().summarize(c);
        const float x = kPanelX, right = ui.width() - 8;
        ui.fill_round(x - 4, kPanelY, right - x + 8, kBottom - kPanelY, 4, colors::kPanel);
        if (in_panel_) ui.frame_round(x - 4, kPanelY, right - x + 8, kBottom - kPanelY, 4, 1, colors::kOutline);
        // The car turning in the arcade showroom at the right, the name and the figures beside it.
        const SDL_FRect pic{right - 100, kPanelY + 2, 100, 50};
        PickerCar pc;
        pc.label = c.label, pc.name = name_at(sel_), pc.model = s.model;
        const bool has_picture = turntable_.draw(app, pic, db(), pc, 0, art_);
        const float text_w = (has_picture ? pic.x - 8 : right) - x;
        float y = kPanelY + 6;
        ui.text(x, y, Ui::clip(name_at(sel_), text_w), colors::kAccent);
        std::string sub = maker_at(sel_);
        if (s.year) sub += fmt("  %u", s.year);
        ui.text(x, y + 14, Ui::clip(sub, text_w), colors::kDim);
        const bool sold = !(gt_->car_flags(c.label) & 1);
        const std::string figures = fmt("%u PS   %u kg   %s   ", s.power_ps, s.weight_kg, s.drive.c_str()) +
                                    (sold ? game::format_credits(gt_->car_price(c.label)) + " Cr" : std::string("Not for sale"));
        ui.text(x, y + 28, Ui::clip(figures, text_w), colors::kText);
        // The car's buttons, each with its pad button.
        float bx = x;
        auto button = [&](const std::string& label, int id) {
            const UiRect b{bx, kPanelY + 52, std::max(80.0f, ui.tab_width(label)), button_h()};
            ui.button(b, label, false, false);
            hits_.add(b, id);
            bx = b.right() + 6;
        };
        if (can_export_car()) button("{Start} Export car", kExportCar);
        const StockWheels w = stock_wheels(app, c);
        if (!w.rim.empty()) button(w.exported ? "{Select} Remove wheels from shop" : "{Select} Export wheels to shop", kWheels);
        // The tabs.
        static const char* const kTabNames[] = {"Specifications", "Power & torque", "Tune shop parts", "Events"};
        float tx = x;
        const float th = touch_ ? 20 : 15;
        for (int t = 0; t < kTabs; ++t) {
            const float w = ui.tab(tx, kBodyY - th - 4, th, kTabNames[t], t == tab_, false);
            hits_.add({tx, kBodyY - th - 4, w, th}, kTab, t);
            tx += w + 4;
        }
        // The details, clipped to the panel and scrolled.
        hits_.add({x - 4, kBodyY, right - x + 8, kBottom - kBodyY}, kPanel);
        set_clip(app, ui, {x - 4, kBodyY, right - x + 8, kBottom - kBodyY - 2});
        const float top = kBodyY + 2 - panel_top_;
        float h = 0;
        switch (tab_) {
        case kSpecs: h = render_specs(app, ui, c, s, x, top, right); break;
        case kCurve: h = render_curve(app, ui, c, x, top, right); break;
        case kParts: h = render_parts(ui, c, x, top, right); break;
        case kEvents: h = render_events(ui, c, x, top, right); break;
        default: break;
        }
        SDL_SetRenderClipRect(app.renderer(), nullptr);
        panel_height_ = h;
        const float room = kBottom - kBodyY;
        if (h > room) ui.scrollbar({x - 4, kBodyY, right - x + 10, room}, h, panel_top_);
    }

    // The renderer's clip, in UI units (the UI is drawn in its logical units).
    static void set_clip(App& app, Ui&, const UiRect& r) {
        const SDL_Rect c{int(r.x), int(r.y), int(r.w), int(r.h)};
        SDL_SetRenderClipRect(app.renderer(), &c);
    }

    // Rows: a heading, or a label and its value (wrapped).
    struct Rows {
        Ui& ui;
        float x, right, top, y;
        void heading(const std::string& t) {
            y += y > top ? 4 : 0;
            ui.text(x, y, t, colors::kAccent);
            y += 13;
        }
        void row(const std::string& label, const std::string& value, Color c = colors::kText) {
            ui.text(x + 6, y, label, colors::kDim);
            for (const std::string& line : Ui::wrap(value, right - x - 130)) ui.text(x + 128, y, line, c), y += 12;
        }
    };

    float render_specs(App& app, Ui& ui, const data::Car& c, const CarDatabase::Summary& s, float x, float top, float right) {
        Rows r{ui, x, right, top, top};
        r.heading("Engine");
        r.row("Type", s.layout + (s.aspiration.empty() ? "" : "  " + s.aspiration));
        r.row("Displacement", s.displacement);
        r.row("Power", fmt("%u PS at %s", s.power_ps, s.power_rpm.c_str()));
        r.row("Torque", fmt("%.1f kgf-m at %s", double(s.torque_kgfm), s.torque_rpm.c_str()));
        r.heading("Dimensions & Weight");
        r.row("Dimensions", fmt("%u x %u x %u mm", s.length_mm, s.width_mm, s.height_mm));
        r.row("Wheelbase", fmt("%u mm", s.wheelbase_mm));
        if (auto b = db().body(c.parts[5])) r.row("Tread F/R", fmt("%u / %u mm", b->front_tread_mm, b->rear_tread_mm));
        r.row("Weight", fmt("%u kg (front %u%%)", s.weight_kg, s.front_weight_pct));
        if (s.weight_kg && s.power_ps) r.row("Power/weight", fmt("%.2f kg/PS", double(s.weight_kg) / s.power_ps));
        r.heading("Drivetrain");
        r.row("Drivetrain", s.drive);
        r.row("Gearbox", fmt("%u-speed, final %.3f", s.gears, double(s.final_drive)));
        std::string ratios;
        for (float q : s.ratios) ratios += fmt("%.3f ", double(q));
        r.row("Ratios", ratios);
        r.row("Tires", s.front_tire == s.rear_tire ? s.front_tire : "F " + s.front_tire + ", R " + s.rear_tire);
        r.heading("Price");
        r.row("Price", gt_->car_flags(c.label) & 1 ? game::format_credits(gt_->car_price(c.label)) + " Cr (not for sale)"
                                                  : game::format_credits(gt_->car_price(c.label)) + " Cr");
        r.heading("Wheels");
        const StockWheels w = stock_wheels(app, c);
        r.row("Stock wheels", w.rim.empty() ? "none to sell"
                              : !w.exported ? "not at the wheel shop"
                              : w.on        ? "at the wheel shop (" + Ui::clip(wheel_maker(c), 120) + ")"
                                            : "in the wheel shop's mod, which is off",
              w.exported && w.on ? colors::kGood : colors::kText);
        r.heading("More");
        r.row("Maker", maker_at(sel_));
        if (s.year) r.row("Year", std::to_string(s.year));
        r.row("Label", c.label);
        r.row("Model", s.model);
        std::string parts;
        for (u64 id : c.parts) {
            if (!id) continue;
            const std::string l = db().label(id);
            if (l.size() >= 3 && l[2] == '_') parts += l.substr(0, 2) + " ";
        }
        r.row("Default parts", parts);
        return r.y - top + 4;
    }

    float render_curve(App& app, Ui& ui, const data::Car& c, float x, float top, float right) {
        auto e = db().engine(c.parts[6]);
        if (!e || e->rpm.size() < 2 || e->torque.size() < e->rpm.size()) {
            ui.text(x, top + 4, "This car has no engine curve.", colors::kDim);
            return 20;
        }
        std::vector<float> power, torque(e->torque.begin(), e->torque.begin() + std::ptrdiff_t(e->rpm.size()));
        float pmax = 1, tmax = 1, peak_p = 0, peak_t = 0;
        int p_rpm = 0, t_rpm = 0;
        for (size_t i = 0; i < e->rpm.size(); ++i) {
            power.push_back(torque[i] * float(e->rpm[i]) / 716.2f);
            if (power.back() > peak_p) peak_p = power.back(), p_rpm = e->rpm[i];
            if (torque[i] > peak_t) peak_t = torque[i], t_rpm = e->rpm[i];
        }
        pmax = std::max(pmax, peak_p) * 1.1f, tmax = std::max(tmax, peak_t) * 1.1f;
        const float gx = x + 30, gy = top + 8, gw = right - gx - 30, gh = 150;
        ui.frame(gx, gy, gw, gh, colors::kOutline);
        const float rpm0 = float(e->rpm.front()), rpm1 = float(e->rpm.back());
        auto px = [&](float rpm) { return gx + gw * (rpm - rpm0) / std::max(1.0f, rpm1 - rpm0); };
        for (int k = int(std::ceil(rpm0 / 1000)); float(k) * 1000 <= rpm1; ++k) { // (the grid every 1,000 rpm)
            const float lx = px(float(k) * 1000);
            ui.fill(lx, gy, 1, gh, Color{50, 54, 70});
            ui.text_center_in(lx - 10, 20, gy + gh + 3, std::to_string(k), colors::kDim);
        }
        ui.text(gx + gw - 60, gy + gh + 14, "x 1,000 rpm", colors::kDim);
        const Color kPowerColor = colors::kAccent, kTorqueColor{90, 160, 240};
        auto line = [&](const std::vector<float>& v, float vmax, Color col) {
            std::vector<SDL_FPoint> pts;
            for (size_t i = 0; i < v.size(); ++i) pts.push_back({px(float(e->rpm[i])), gy + gh - gh * v[i] / vmax});
            SDL_SetRenderDrawColor(app.renderer(), col.r, col.g, col.b, 255);
            for (int o = 0; o < 2; ++o) { // (two lines half a unit apart: a thicker line)
                std::vector<SDL_FPoint> p = pts;
                for (SDL_FPoint& q : p) q.y += float(o) * 0.5f;
                SDL_RenderLines(app.renderer(), p.data(), int(p.size()));
            }
        };
        line(torque, tmax, kTorqueColor);
        line(power, pmax, kPowerColor);
        ui.text_right(gx - 4, gy, fmt("%.0f", double(pmax)), kPowerColor);
        ui.text_right(gx - 4, gy + 10, "PS", kPowerColor);
        ui.text(gx + gw + 4, gy, fmt("%.0f", double(tmax)), kTorqueColor);
        ui.text(gx + gw + 4, gy + 10, "kgf-m", kTorqueColor);
        float y = gy + gh + 28;
        auto peak = [&](const char* what, const std::string& value, Color col) {
            ui.fill(x + 6, y + 3, 10, 3, col);
            ui.text(x + 22, y, what, colors::kDim);
            ui.text(x + 128, y, value, colors::kText);
            y += 12;
        };
        peak("Power", fmt("%.0f PS at %d rpm", double(peak_p), p_rpm), kPowerColor);
        peak("Torque", fmt("%.1f kgf-m at %d rpm", double(peak_t), t_rpm), kTorqueColor);
        ui.text(x + 22, y, "Catalogue", colors::kDim);
        ui.text(x + 128, y, fmt("%u PS, %.1f kgf-m", e->power_ps, double(e->torque_kgfm)), colors::kText);
        y += 12;
        return y - top + 4;
    }

    float render_parts(Ui& ui, const data::Car& c, float x, float top, float right) {
        static const TableId kTables[] = {
            TableId::Muffler,  TableId::Computer,    TableId::PortPolish, TableId::EngineBalance,
            TableId::Displacement, TableId::NaTune,  TableId::TurbineKit, TableId::Intercooler,
            TableId::Flywheel, TableId::Clutch,      TableId::PropellerShaft, TableId::Gear,
            TableId::Lsd,      TableId::Suspension,  TableId::Brake,      TableId::BrakeController,
            TableId::Lightweight,
        };
        Rows r{ui, x, right, top, top};
        for (TableId t : kTables) {
            bool any = false;
            for (const data::PartInfo& p : db().parts_for(t, c.label)) {
                if (!p.stage) continue;
                if (!any) r.heading(data::table_name(t)), any = true;
                ui.text(x + 6, r.y, fmt("Stage %u", p.stage), colors::kText);
                ui.text_right(right - 4, r.y, game::format_credits(gt_->part_price(p.price)) + " Cr", colors::kDim);
                r.y += 12;
            }
        }
        if (r.y == top) {
            ui.text(x, top + 4, "The tune shop sells no parts for this car.", colors::kDim);
            return 20;
        }
        return r.y - top + 4;
    }

    // The GT Mode series a car as sold may enter: each one's car rules (drivetrain, aspiration, class,
    // regulation) over its races; the player's licences and tyres aside.
    struct SeriesEntry {
        std::string league, title, why;
        bool allowed = true;
    };
    std::map<std::string, std::vector<SeriesEntry>> entries_;
    const std::vector<SeriesEntry>& entries(const data::Car& c) {
        auto it = entries_.find(c.label);
        if (it != entries_.end()) return it->second;
        std::vector<SeriesEntry>& out = entries_[c.label];
        const std::optional<game::GarageCar> car = gt_->make_car(c.label);
        for (const game::RaceSeries* s : series_) {
            if (s->races.empty()) continue;
            SeriesEntry e;
            e.league = league_title(s->page);
            auto t = titles_.find(s->page);
            e.title = t != titles_.end() ? t->second : s->id;
            for (const std::string& code : s->races) {
                if (!car) break;
                const game::EntryResult r = gt_->check_entry(code, *car);
                const std::optional<game::EventRules> rules = gt_->rules(code);
                if (!(r.drivetrain || r.aspiration || r.car_class || r.regulation) || !rules) continue;
                e.allowed = false;
                static const char* const kDrive[] = {"", "FF", "FR", "4WD", "MR", "RR"};
                static const char* const kClass[] = {"", "race and rally cars", "tuned cars", "stock production cars"};
                if (r.regulation) e.why = "Only the cars on its list";
                else if (r.drivetrain) e.why = std::string("Drivetrain: ") + kDrive[std::clamp(rules->drivetrain, 0, 5)] + " only";
                else if (r.aspiration) e.why = rules->aspiration == 1 ? "Aspiration: NA only" : "Aspiration: turbo only";
                else e.why = std::string("Only ") + kClass[std::clamp(rules->car_class, 0, 3)];
                break;
            }
            if (!car) e.allowed = false, e.why = "Not a GT Mode car";
            out.push_back(std::move(e));
        }
        return out;
    }

    float render_events(Ui& ui, const data::Car& c, float x, float top, float right) {
        const std::vector<SeriesEntry>& list = entries(c);
        float y = top;
        int allowed = 0;
        for (const SeriesEntry& e : list) allowed += e.allowed;
        ui.text(x, y, fmt("As sold, this car may enter %d of %zu events.", allowed, list.size()), colors::kText);
        y += 14;
        std::string league;
        for (const SeriesEntry& e : list) {
            if (e.league != league) {
                league = e.league;
                y += 4;
                ui.text(x, y, league, colors::kAccent);
                y += 13;
            }
            ui.fill_circle(x + 9, y + 4, 3, e.allowed ? colors::kGood : colors::kBad);
            ui.text(x + 18, y, Ui::clip(e.title, right - x - 30), e.allowed ? colors::kText : colors::kDim);
            y += 12;
            if (!e.allowed && !e.why.empty())
                for (const std::string& line : Ui::wrap(e.why, right - x - 30)) ui.text(x + 26, y, line, colors::kBad), y += 11;
        }
        return y - top + 4;
    }
};

} // namespace

GT3R_REGISTER_PLAYER_SCREEN(database, "database", "Car database",
                     "Browse the car catalogue: specs, torque curves, upgrades and the events each car may enter.", 10,
                     [] { return std::make_unique<DatabaseScreen>(); });

} // namespace gt3r
