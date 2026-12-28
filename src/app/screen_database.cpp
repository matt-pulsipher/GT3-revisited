// GT3's regional catalog, tuning tables and event rules. The Revisited
// browser keeps the index separate from the selected car's details.

#include "app/disc_text.h"
#include "app/app.h"
#include "app/gt_mode_titles.h"
#include "app/vehicle_catalog.h"
#include "app/screen_registry.h"
#include "app/shop_labels.h"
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

using Result = VehicleCatalog::Result;

class DatabaseScreen : public Screen {
public:
    bool landscape_ui() const override { return true; }
    void cancel_contact() override { pointer_.clear(); view_.cancel(); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); view_.event(e); }
    bool clickable(float x, float y) const override { return view_.clickable(x, y); }

    void update(App& app, double dt) override {
        if (!loaded_) load(app);
        const Result result = view_.update(app.window(), app.menu(), pointer_.take(), dt);
        if (result == Result::Back) return app.pop();
        if (!gt_ || !view_.source()) return;
        const auto& c = car();
        if (result == Result::Export && !db().mod_car(c.label)) export_cars(app, {c.label});
        if (result == Result::Wheels) {
            toggle_stock_wheels(app, c);
            shown_.reset();
        }
        if (result == Result::ExportAll) {
            // A filter never changes the meaning of "all disc cars".
            std::vector<std::string> all;
            for (const auto& item : db().cars())
                if (!item.label.starts_with("sample") && !db().mod_car(item.label)) all.push_back(item.label);
            export_cars(app, all);
        }
    }

    void render(App& app, Ui& ui) override {
        view_.busy = !loaded_;
        view_.actions.clear();
        if (view_.source()) {
            const auto& c = car();
            if (!db().mod_car(c.label)) view_.actions.push_back({Result::Export, "Export car"});
            if (const auto& w = stock_wheels(app, c); !w.rim.empty())
                view_.actions.push_back({Result::Wheels, w.exported ? "Remove wheels from shop" : "Export wheels to shop"});
            view_.actions.push_back({Result::ExportAll, "Export all disc cars"});
            if (shown_ != view_.source() || tab_ != view_.tab()) {
                shown_ = view_.source();
                tab_ = view_.tab();
                build_sheet(app, c);
            }
        }
        view_.draw(ui, sheet_, &app.overlays);
    }

private:
    std::unique_ptr<game::GtMode> gt_;
    text::JisTable jis_;
    std::map<std::string, std::string> titles_;
    std::vector<const game::RaceSeries*> series_;
    bool status_bad_ = false, loaded_ = false;
    PointerInput pointer_;
    VehicleCatalog view_;
    VehicleSheet sheet_;
    std::optional<size_t> shown_;
    VehicleCatalog::Tab tab_ = VehicleCatalog::Tab::Specs;

    const CarDatabase& db() const { return gt_->db(); }
    const data::Car& car() const { return db().cars()[*view_.source()]; }
    std::string text_for_ui(const std::string& s) const { return text::game_text_for_ui(s, jis_.empty() ? nullptr : &jis_); }

    void load(App& app) {
        loaded_ = true;
        if (!app.vfs()) {
            view_.error = "No disc loaded";
            return;
        }
        jis_ = disc_characters(*app.vfs());
        // The GT Mode data (the region's database and game config): prices and the events' rules as
        // the game has them, through the same rules as the dealers and races (GtMode).
        auto data = std::make_shared<game::GtData>();
        if (!data->load(menu::flow::vfs_reader(*app.vfs()))) {
            view_.error = data->error();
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
        std::vector<VehicleRecord> rows;
        for (size_t i = 0; i < db().cars().size(); ++i) {
            const data::Car& c = db().cars()[i];
            if (c.label.starts_with("sample")) continue;
            const auto s = db().summarize(c);
            const auto price = gt_->car_price(c.label);
            rows.push_back({i, c.maker == "-" ? "" : text_for_ui(c.maker), text_for_ui(c.latin_name.empty() ? c.label : c.latin_name),
                            s.year, s.power_ps, s.weight_kg, price,
                            gt_->car_flags(c.label) & 1 ? "Not for sale" : game::format_credits(price) + " Cr"});
        }
        view_.load(std::move(rows), VehicleCatalog::Edition::Cars, "PS");
    }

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
        view_.status = status_bad_ ? "Export failed: " + err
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
            view_.status = status_bad_ ? "Could not remove them: " + err : "Stock wheels removed from the wheel shop";
        } else {
            status_bad_ = !data::export_stock_wheel(dir, key, source_name(app), w.rim, wheel_maker(c), car_name(c), &err);
            view_.status = status_bad_ ? "Could not add them: " + err : "Stock wheels sold at the wheel shop (" + wheel_maker(c) + ")";
        }
        app.rescan_mods();
        wheels_.clear();
        if (!status_bad_ && !w.exported && !stock_wheels(app, c).on) view_.status += "; turn on " + mod + " in Mods";
    }

    void build_sheet(App& app, const data::Car& c) {
        const auto s = db().summarize(c);
        sheet_ = {};
        sheet_.origin = c.maker == "-" ? "" : text_for_ui(c.maker);
        if (s.year) sheet_.origin += "   " + std::to_string(s.year);
        sheet_.price = gt_->car_flags(c.label) & 1 ? "Not for sale" : game::format_credits(gt_->car_price(c.label)) + " Cr";
        sheet_.measures = {s.power_ps ? fmt("%u PS", s.power_ps) : "-",
                           s.weight_kg ? fmt("%u kg", s.weight_kg) : "-", s.drive};
        switch (tab_) {
        case VehicleCatalog::Tab::Specs: specs(app, c, s); break;
        case VehicleCatalog::Tab::Power: curve(c); break;
        case VehicleCatalog::Tab::Parts: parts(c); break;
        case VehicleCatalog::Tab::Events: events(c); break;
        }
    }

    void specs(App& app, const data::Car& c, const CarDatabase::Summary& s) {
        auto& r = sheet_;
        r.heading("Engine");
        r.row("Type", s.layout.ends_with(" -") ? s.layout.substr(0, s.layout.size() - 2) : s.layout);
        if (!s.aspiration.empty() && s.aspiration != "-") r.row("Aspiration", s.aspiration);
        r.row("Displacement", catalog_unit(s.displacement, "cc"));
        const auto speed = [](const std::string& rpm) {
            return rpm.empty() || rpm.front() == '-' ? "" : " at " + catalog_unit(rpm, "rpm");
        };
        // Some race cars have an engine curve but no published output.
        r.row("Power", s.power_ps ? fmt("%u PS", s.power_ps) + speed(s.power_rpm) : "Not listed");
        r.row("Torque", s.torque_kgfm > 0 ? fmt("%.1f kgf-m", double(s.torque_kgfm)) + speed(s.torque_rpm) : "Not listed");
        r.heading("Chassis");
        r.row("L / W / H", fmt("%u x %u x %u mm", s.length_mm, s.width_mm, s.height_mm));
        r.row("Wheelbase", fmt("%u mm", s.wheelbase_mm));
        if (auto b = db().body(c.parts[5])) r.row("Tread F/R", fmt("%u / %u mm", b->front_tread_mm, b->rear_tread_mm));
        if (s.front_weight_pct) r.row("Front weight", fmt("%u%%", s.front_weight_pct));
        if (s.weight_kg && s.power_ps) r.row("Weight / power", fmt("%.2f kg/PS", double(s.weight_kg) / s.power_ps));
        r.heading("Drivetrain");
        r.row("Gearbox", fmt("%u-speed, final %.3f", s.gears, double(s.final_drive)));
        std::string ratios;
        for (float q : s.ratios) {
            if (q <= 0) { // Adjustable gearboxes use a negative sentinel for computed ratios.
                ratios = "Adjustable";
                break;
            }
            if (!ratios.empty()) ratios += "  ";
            ratios += fmt("%.3f", double(q));
        }
        if (!ratios.empty()) r.row("Ratios", ratios);
        r.heading("Wheels");
        const auto tire = [&](TableId table, u64 id) {
            const auto t = db().tire(table, id);
            return t ? tuning::tire_name(*t, db().record(TableId::TireSize, t->size)) : std::string();
        };
        const auto front = tire(TableId::FrontTire, c.parts[22]), rear = tire(TableId::RearTire, c.parts[23]);
        if (front == rear) r.row("Tires", front);
        else {
            r.row("Front tires", front);
            r.row("Rear tires", rear);
        }
        const StockWheels w = stock_wheels(app, c);
        r.row("Wheel shop", w.rim.empty() ? "Unavailable"
                             : !w.exported ? "Not exported"
                             : w.on        ? wheel_maker(c)
                                           : "Mod disabled",
              w.exported && w.on ? VehicleSheet::Kind::Good : VehicleSheet::Kind::Fact);
        r.heading("Disc data");
        r.row("Car ID", c.label);
        r.row("Model", s.model);
        std::string parts;
        for (u64 id : c.parts) {
            if (!id) continue;
            const std::string l = db().label(id);
            if (l.size() >= 3 && l[2] == '_') parts += l.substr(0, 2) + " ";
        }
        r.row("Default parts", parts);
    }

    void curve(const data::Car& c) {
        const auto e = db().engine(c.parts[6]);
        if (!e || e->rpm.size() < 2 || e->torque.size() < e->rpm.size()) return sheet_.note("No engine curve for this car.");
        auto& graph = sheet_.curve.emplace();
        graph.power_unit = "PS";
        graph.torque_unit = "kgf-m";
        float peak_p = 0, peak_t = 0;
        int p_rpm = 0, t_rpm = 0;
        for (size_t i = 0; i < e->rpm.size(); ++i) {
            graph.rpm.push_back(float(e->rpm[i]));
            graph.torque.push_back(e->torque[i]);
            graph.power.push_back(graph.torque[i] * graph.rpm[i] / 716.2f);
            if (graph.power[i] > peak_p) peak_p = graph.power[i], p_rpm = e->rpm[i];
            if (graph.torque[i] > peak_t) peak_t = graph.torque[i], t_rpm = e->rpm[i];
        }
        sheet_.row("Power", fmt("%.0f PS at %d rpm", double(peak_p), p_rpm));
        sheet_.row("Torque", fmt("%.1f kgf-m at %d rpm", double(peak_t), t_rpm));
        if (e->power_ps && e->torque_kgfm > 0)
            sheet_.row("Catalog", fmt("%u PS, %.1f kgf-m", e->power_ps, double(e->torque_kgfm)));
    }

    void parts(const data::Car& c) {
        static const TableId kTables[] = {
            TableId::Muffler,  TableId::Computer,    TableId::PortPolish, TableId::EngineBalance,
            TableId::Displacement, TableId::NaTune,  TableId::TurbineKit, TableId::Intercooler,
            TableId::Flywheel, TableId::Clutch,      TableId::PropellerShaft, TableId::Gear,
            TableId::Lsd,      TableId::Suspension,  TableId::Brake,      TableId::BrakeController,
            TableId::Lightweight,
        };
        auto& r = sheet_;
        std::string previous;
        for (TableId t : kTables) {
            const int slot = game::part_slot(int(t));
            const std::string stock = slot < 0 ? "" : db().label(c.parts[size_t(slot)]);
            for (const data::PartInfo& p : db().parts_for(t, c.label)) {
                if (!p.stage) continue;
                const auto [category, stage] = tuning::part_name(t, p.stage);
                if (category != previous) r.heading(previous = category);
                const bool fitted = !stock.empty() && stock == p.label;
                const auto price = p.price ? game::format_credits(gt_->part_price(p.price)) + " Cr" : "Free";
                r.row(stage == "Price" && fitted ? "As sold" : stage, fitted ? "Stock" : price);
            }
        }
        if (r.empty()) r.note("No tuning parts for this car.");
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
                if (r.regulation) e.why = "Car not on entry list";
                else if (r.drivetrain) e.why = std::string(kDrive[std::clamp(rules->drivetrain, 0, 5)]) + " only";
                else if (r.aspiration) e.why = rules->aspiration == 1 ? "NA only" : "Turbo only";
                else e.why = std::string("Only ") + kClass[std::clamp(rules->car_class, 0, 3)];
                break;
            }
            if (!car) e.allowed = false, e.why = "Not a GT Mode car";
            out.push_back(std::move(e));
        }
        return out;
    }

    void events(const data::Car& c) {
        const auto& list = entries(c);
        const auto allowed = std::count_if(list.begin(), list.end(), [](const auto& e) { return e.allowed; });
        sheet_.row("Eligible as sold", std::to_string(allowed) + " of " + std::to_string(list.size()));
        std::string league;
        for (const auto& e : list) {
            if (e.league != league) sheet_.heading(league = e.league);
            sheet_.row(e.title, e.allowed ? "Eligible" : e.why, e.allowed ? VehicleSheet::Kind::Good : VehicleSheet::Kind::Bad);
        }
    }
};

} // namespace

GT3R_REGISTER_PLAYER_SCREEN(database, "database", "Car database",
                     "Browse the car catalogue: specs, torque curves, upgrades and the events each car may enter.", 10,
                     [] { return std::make_unique<DatabaseScreen>(); });

} // namespace gt3r
