// The suspended races (Home -> Suspended race): the one saved from the pause menu and the one a phone saved as the game went
// to the background, each with what it is, to resume or to delete.

#include "app/app.h"
#include "app/screen_gt3menu.h"
#include "app/screen_race.h"
#include "app/suspend_ux.h"

#include "base/log.h"
#include "game/data/car_database.h"
#include "game/gt_mode_menu.h"
#include "game/gt_save.h"
#include "menu/flow/game_hooks.h"
#include "menu/flow/menu_set.h"
#include "race/exact_setup.h"
#include "race/suspend_gt_mode.h"

#include <algorithm>
#include <cmath>

namespace gt3r {
namespace {

namespace susp = race::suspend;

class SuspendedScreen : public Screen {
public:
    bool clickable(float x, float y) const override { return hits_.at(x, y) != nullptr; }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e); }
    TouchLayout touch_layout() const override { return TouchLayout::None; }
    bool adaptive_ui() const override { return true; }

    void update(App& app, double) override {
        if (resuming_) {
            resuming_ = false;
            if (row_ < int(runs_.size())) resume(app, runs_[size_t(row_)]);
            look_ = 0;
            return;
        }
        if (--look_ <= 0) {
            look_ = 30;
            refresh(app);
        }
        if (runs_.empty()) { // deleted, or finished
            app.pop();
            return;
        }
        const int rows = int(runs_.size()) + 1; // the last: Back
        const MenuInput& m = app.menu();
        int row = row_, col = col_;
        bool choose = m.pressed(PadButton::Cross);
        if (int v = m.vertical()) row = (row + v + rows) % rows;
        if (m.horizontal()) col = 1 - col;
        for (const PointerInput::Action& a : pointer_.take()) {
            using K = PointerInput::Action::Kind;
            if (a.kind == K::Back) {
                app.pop();
                return;
            }
            if (a.kind != K::Hover && a.kind != K::Click) continue;
            if (const HitArea* h = hits_.at(a.x, a.y)) {
                row = h->id, col = h->arg;
                choose = choose || a.kind == K::Click;
            }
        }
        if (row != row_ || col != col_) confirm_ = false;
        row_ = std::clamp(row, 0, rows - 1), col_ = col;
        if (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) {
            if (confirm_) confirm_ = false;
            else app.pop();
            return;
        }
        if (!choose) return;
        if (row_ == rows - 1) app.pop();
        else if (col_ == 1 && !confirm_) confirm_ = true; // (a second press deletes)
        else if (col_ == 1) remove(app, runs_[size_t(row_)]);
        else if (!runs_[size_t(row_)].blocked) resuming_ = true, message_.clear();
    }

    void render(App&, Ui& ui) override {
        const UiRect& S = ui.safe();
        const bool touch = ui.touch();
        ui.header("Suspended race", "");
        hits_.clear();
        const float button_h = touch ? 28.0f : 18.0f, card_h = button_h + 52;
        float y = S.y + (touch ? 40.0f : 34.0f);
        const float x = S.x + 12, w = std::min(S.w - 24, 560.0f);
        auto button = [&](const UiRect& r, const std::string& label, int row, int col, bool primary) {
            ui.button(r, label, row == row_ && (col == col_ || row == int(runs_.size())), false, primary);
            hits_.add(r, row, col);
        };
        for (size_t i = 0; i < runs_.size(); ++i) {
            const Row& r = runs_[i];
            ui.fill_round(x, y, w, card_h, 4, colors::kPanel);
            ui.text(x + 10, y + 7, Ui::clip(r.title, w - 20), int(i) == row_ ? colors::kAccent : colors::kText);
            ui.text(x + 10, y + 20, Ui::clip(r.car, w - 20));
            ui.text(x + 10, y + 33, Ui::clip(r.blocked ? kMovedOn : r.detail, w - 20), r.blocked ? colors::kBad : colors::kDim);
            const float by = y + 46;
            const bool asking = confirm_ && int(i) == row_;
            float bx = x + 10;
            if (!r.blocked) {
                button({bx, by, 110, button_h}, "Resume", int(i), 0, true);
                bx += 118;
            }
            button({bx, by, 150, button_h}, asking ? "Delete: press again" : "Delete", int(i), 1, false);
            y += card_h + 8;
        }
        button({x, y, 110, button_h}, "Back", int(runs_.size()), 0, false);
        const std::string note = resuming_ ? "Resuming the race..." : message_;
        if (!note.empty()) ui.text(x + 122, y + std::floor((button_h - Ui::kChar) / 2), Ui::clip(note, w - 122), colors::kAccent);
        if (!touch) ui.footer("{Arrows}: select    {Cross}: choose    {Triangle}: back");
    }

private:
    static constexpr const char* kMovedOn = "Your game has moved on since this race was suspended, so it cannot be resumed.";
    struct Row {
        susp::SuspendedRun run;
        std::string title, car, detail;
        bool blocked = false; // the game it belongs to is not the one saved now
    };

    static susp::SuspendSaves saves(App& app) { return {game::user_data_dir(), app.vfs()->disc_key()}; }

    void refresh(App& app) {
        const susp::SuspendSaves s = saves(app);
        std::string stamp = s.stamp();
        if (stamp == stamp_) return;
        stamp_ = std::move(stamp);
        runs_.clear();
        confirm_ = false;
        for (susp::SuspendedRun& run : s.runs()) {
            Row r;
            const suspend_ux::RunText text = suspend_ux::run_text(run);
            r.title = text.title, r.car = text.car, r.detail = text.detail;
            r.blocked = run.probe.launch->base_save_existed && !game_unchanged(app, *run.probe.launch);
            r.run = std::move(run);
            runs_.push_back(std::move(r));
        }
        row_ = std::clamp(row_, 0, int(runs_.size()));
        if (row_ < int(runs_.size()) && runs_[size_t(row_)].blocked) col_ = 1;
    }

    // Whether the saved game is the one the race was suspended in.
    static bool game_unchanged(App& app, const susp::xs::LaunchMetadata& launch) {
        game::ensure_gt_mode_session(menu::flow::vfs_reader(*app.vfs())); // this disc's region's saves
        std::string error;
        const std::optional<game::GameState> saved = game::read_save(game::current_save_path(), &error);
        return saved && susp::canonical_state_sha256(*saved) == launch.base_save_state_sha256;
    }

    void remove(App& app, const Row& r) {
        confirm_ = false;
        message_ = saves(app).remove_run(r.run.probe.resume->run_id) ? "" : "The suspended race could not be deleted.";
        look_ = 0;
        col_ = 0;
    }

    void resume(App& app, const Row& row) {
        std::string error;
        std::optional<susp::RecoveredCheckpoint> file = saves(app).store(row.run.kind).read(&error);
        if (!file) {
            message_ = "The suspended race could not be read.";
            LOG_WARN("Suspend: no checkpoint to resume: %s", error.c_str());
            return;
        }
        try {
            const auto read = menu::flow::vfs_reader(*app.vfs());
            std::shared_ptr<const sim::exact::ProgramData> program = race::exact_program_data(*app.vfs(), &error);
            if (!program) throw FormatError(error);
            data::CarDatabase db;
            if (!db.load(*app.vfs())) throw FormatError("the car database cannot be loaded");
            std::optional<Bytes> course = app.vfs()->read(course_file_path(*app.vfs(), file->context.course_label));
            if (!course) throw FormatError("the checkpoint course is missing");
            susp::Environment env;
            env.program = program;
            env.db = &db;
            env.course = sim::exact::RaceCourse::load(*course, *program);
            env.identity = suspend_ux::identity(app, *program, 0);
            susp::RestoredCheckpoint box = susp::restore_checkpoint(file->bytes, env);
            if (!box.launch) throw FormatError("the checkpoint has no launch");
            if (!susp::launch_fits_conductor(box.launch->mode, box.record.kind))
                throw FormatError("checkpoint launch does not match its race");
            if (!suspend_ux::valid_launch_context(db, box, &error)) throw FormatError(error);
            const menu::flow::GameRequest request = susp::request_from_launch_metadata(*box.launch);
            if (!request.practice) {
                // The menus it returns to are looked up first: nothing of the game changes when they are not there.
                const menu::flow::MenuSet menus(read, box.launch->resume_set, app.language());
                const menu::flow::MenuSet::PageRef page = menus.page(box.launch->resume_page);
                if (!page || !page.flow || box.launch->resume_focus >= int(page.flow->items.size()))
                    throw FormatError("the menu the checkpoint returns to is not there");
                if (!game::ensure_gt_mode_session(read)) throw FormatError("the saved game cannot be loaded");
                if (susp::career_launch(request) && !susp::restore_career(*box.launch, read, &error)) {
                    LOG_INFO("Suspend: the saved game is not the race's: %s", error.c_str());
                    message_ = "Your game has moved on since this race was suspended.";
                    return;
                }
                game::retain_gt_mode_session_once(); // (for the menus under the race)
            }
            std::unique_ptr<Screen> screen = make_suspended_race_screen(request, std::move(box));
            if (!request.practice) app.push(make_suspended_gt3menu_screen(request));
            app.push(std::move(screen));
        } catch (const std::exception& e) {
            message_ = susp::restore_error_message(susp::restore_error_category(e.what()));
            LOG_WARN("Suspend: resume failed (%s save, generation %llu): %s",
                     file->source == susp::SlotSource::Main ? "main" : "backup", (unsigned long long)file->context.generation,
                     e.what());
        }
    }

    std::vector<Row> runs_;
    std::string stamp_, message_;
    int row_ = 0, col_ = 0; // col: 0 Resume, 1 Delete
    int look_ = 0;          // updates until the files are looked at again
    bool confirm_ = false, resuming_ = false;
    PointerInput pointer_;
    HitList hits_;
};

} // namespace

std::unique_ptr<Screen> make_suspended_screen() { return std::make_unique<SuspendedScreen>(); }

} // namespace gt3r
