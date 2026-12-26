// The suspended races (Home -> Resume race): the one saved from the pause menu and the one a phone saved as the game went
// to the background, each with what it is, to resume or to delete.

#include "app/app.h"
#include "app/launcher.h"
#include "app/screen_gt3menu.h"
#include "app/screen_race.h"
#include "app/suspend_resume.h"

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
    bool clickable(float x, float y) const override { return menu_.clickable(x, y); }
    void on_event(App&, const SDL_Event& e) override { pointer_.event(e, true); }
    void cancel_contact() override { pointer_.clear(); menu_.cancel(); }
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }

    void update(App& app, double dt) override {
        const auto actions = pointer_.take();
        if (--look_ <= 0) {
            look_ = 30;
            if (refresh(app)) resuming_ = false;
        }
        if (runs_.empty()) return app.pop();
        if (resuming_) {
            resuming_ = false;
            resume(app, runs_[size_t(menu_.index())]);
            look_ = 0;
            return;
        }
        using Result = ResumeMenu::Result;
        const int before = menu_.index();
        const Result action = menu_.update(app.menu(), actions, dt);
        if (menu_.index() != before) message_.clear();
        if (action == Result::Back) return app.pop();
        if (action == Result::Wait || refresh(app)) return;
        const Row& row = runs_[size_t(menu_.index())];
        if (action == Result::Remove) {
            message_ = suspend_ux::suspend_saves(app).remove_run(row.run.probe.resume->run_id) ? "" : "Could not delete the suspended race.";
            look_ = 0;
        } else if (!row.blocked) resuming_ = true, message_.clear();
    }

    void render(App&, Ui& ui) override { menu_.render(ui, resuming_ ? "Resuming race..." : message_); }

private:
    struct Row {
        susp::SuspendedRun run;
        bool blocked;
    };

    bool refresh(App& app) {
        const susp::SuspendSaves s = suspend_ux::suspend_saves(app);
        std::string stamp = s.stamp();
        if (stamp == stamp_) return false;
        stamp_ = std::move(stamp);
        runs_.clear();
        std::vector<ResumeMenu::Item> items;
        for (susp::SuspendedRun& run : s.runs()) {
            const auto text = suspend_ux::run_text(run);
            const bool blocked = !suspend_ux::resumable(app, run);
            items.push_back({run.probe.resume->run_id, text.title, text.car + "    " + text.detail,
                             blocked ? "Your saved game has moved on since this race was suspended." : ""});
            runs_.push_back({std::move(run), blocked});
        }
        menu_.assign(std::move(items));
        return true;
    }

    void resume(App& app, const Row& row) {
        message_ = suspend_ux::resume_run(app, row.run, [&app](const menu::flow::GameRequest& r) {
            game::retain_gt_mode_session_once(); // (for the menus under the race)
            app.push(make_suspended_gt3menu_screen(r));
        });
    }

    std::vector<Row> runs_;
    std::string stamp_, message_;
    int look_ = 0;
    bool resuming_ = false;
    PointerInput pointer_;
    ResumeMenu menu_;
};

} // namespace

namespace suspend_ux {

susp::SuspendSaves suspend_saves(App& app) { return {game::user_data_dir(), app.vfs()->disc_key()}; }

bool resumable(App& app, const susp::SuspendedRun& run) {
    const susp::xs::LaunchMetadata& launch = *run.probe.launch;
    if (!launch.base_save_existed) return true;
    game::ensure_gt_mode_session(menu::flow::vfs_reader(*app.vfs())); // this disc's region's saves
    std::string error;
    const std::optional<game::GameState> saved = game::read_save(game::current_save_path(), &error);
    return saved && susp::career_unchanged(launch, *saved);
}

std::string resume_run(App& app, const susp::SuspendedRun& run, const std::function<void(const menu::flow::GameRequest&)>& menus) {
    std::string error;
    std::optional<susp::RecoveredCheckpoint> file = suspend_saves(app).store(run.kind).read(&error);
    if (!file) {
        LOG_WARN("Suspend: no checkpoint to resume: %s", error.c_str());
        return "The suspended race could not be read.";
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
        env.identity = identity(app, *program, 0);
        susp::RestoredCheckpoint box = susp::restore_checkpoint(file->bytes, env);
        if (!box.launch) throw FormatError("the checkpoint has no launch");
        if (!susp::launch_fits_conductor(box.launch->mode, box.record.kind))
            throw FormatError("checkpoint launch does not match its race");
        if (!valid_launch_context(db, box, &error)) throw FormatError(error);
        const menu::flow::GameRequest request = susp::request_from_launch_metadata(*box.launch);
        if (!request.practice) {
            // The menus it returns to are looked up first: nothing of the game changes when they are not there.
            const menu::flow::MenuSet set(read, box.launch->resume_set, app.language());
            const menu::flow::MenuSet::PageRef page = set.page(box.launch->resume_page);
            if (!page || !page.flow || box.launch->resume_focus >= int(page.flow->items.size()))
                throw FormatError("the menu the checkpoint returns to is not there");
            if (!game::ensure_gt_mode_session(read)) throw FormatError("the saved game cannot be loaded");
            if (susp::career_launch(request) && !susp::restore_career(*box.launch, read, &error)) {
                LOG_INFO("Suspend: the saved game is not the race's: %s", error.c_str());
                return "Your game has moved on since this race was suspended.";
            }
        }
        std::unique_ptr<Screen> screen = make_suspended_race_screen(request, std::move(box));
        if (!request.practice) menus(request);
        app.push(std::move(screen));
        return {};
    } catch (const std::exception& e) {
        LOG_WARN("Suspend: resume failed (%s save, generation %llu): %s",
                 file->source == susp::SlotSource::Main ? "main" : "backup", (unsigned long long)file->context.generation,
                 e.what());
        return susp::restore_error_message(susp::restore_error_category(e.what()));
    }
}

} // namespace suspend_ux

void SuspendPrompt::open(susp::SuspendedRun run, std::string go_on, std::string warning) {
    run_ = std::move(run), go_on_ = std::move(go_on), warning_ = std::move(warning);
    message_.clear(), pointer_.clear(), hits_.clear();
    focus_ = 0, released_ = false;
}

SuspendPrompt::Choice SuspendPrompt::update(App& app) {
    const MenuInput& m = app.menu();
    const bool held = m.held(PadButton::Cross) || m.held(PadButton::Circle) || m.held(PadButton::Start);
    if (!released_) released_ = !held;
    bool choose = released_ && (m.pressed(PadButton::Cross) || m.pressed(PadButton::Start));
    if (int d = m.horizontal() ? m.horizontal() : m.vertical()) focus_ = std::clamp(focus_ + d, 0, 2);
    for (const PointerInput::Action& a : pointer_.take()) {
        using K = PointerInput::Action::Kind;
        if (a.kind == K::Back) return Choice::Back;
        if (a.kind != K::Hover && a.kind != K::Click) continue;
        if (const HitArea* h = hits_.at(a.x, a.y)) {
            focus_ = h->id;
            choose = choose || a.kind == K::Click;
        }
    }
    if (released_ && (m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle))) return Choice::Back;
    if (!choose) return Choice::None;
    return focus_ == 0 ? Choice::Resume : focus_ == 1 ? Choice::GoOn : Choice::Back;
}

void SuspendPrompt::render(Ui& ui) {
    hits_.clear();
    if (!run_) return;
    const suspend_ux::RunText t = suspend_ux::run_text(*run_);
    const std::string details[]{t.title, t.car, t.detail};
    resume_prompt(ui, details, message_.empty() ? warning_ : message_, !message_.empty(), go_on_, focus_, hits_);
}

std::unique_ptr<Screen> make_suspended_screen() { return std::make_unique<SuspendedScreen>(); }

} // namespace gt3r
