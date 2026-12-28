// The --screen race selection page (Stage::Select): the time-trial course / car picker
// and the saved-replay list.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/disc_text.h"
#include "app/screen_race_impl.h"

namespace gt3r::race_screen {

bool RaceScreen::clickable(float x, float y) const {
    if (!landscape_ui()) return editor_ && editor_->clickable(x, y);
    return show_replays_ ? replay_tools_.at(x, y) || replay_list_.at(x, y) >= 0 : drive_lists_.clickable(x, y);
}

void RaceScreen::cancel_contact() {
    select_pointer_.clear();
    drive_lists_.cancel();
    replay_list_.cancel();
}

void RaceScreen::prepare_lists() {
    if (drive_lists_.cars.size() == cars_.size() && drive_lists_.courses.size() == courses_.size()) return;
    const auto jis = app_ && app_->vfs() ? disc_characters(*app_->vfs()) : text::JisTable{};
    drive_lists_.courses.clear();
    drive_lists_.cars.clear();
    for (const auto& c : courses_) drive_lists_.courses.push_back({text::game_text_for_ui(c.name, &jis), c.label});
    for (const auto& c : cars_) {
        const auto* car = db_.car(c.label);
        const auto& name = car && !car->latin_name.empty() ? car->latin_name : c.name;
        std::string row = text::game_text_for_ui(name, &jis);
        if (car && !car->maker.empty() && car->maker != "-") {
            const auto maker = text::game_text_for_ui(car->maker, &jis);
            if (!row.starts_with(maker)) row = maker + " " + row;
        }
        if (car && car->year) row += "   " + std::to_string(car->year);
        drive_lists_.cars.push_back({std::move(row), c.label + c.model});
    }
    drive_lists_.open(course_sel_, car_sel_);
}

void RaceScreen::update_select(App& app) {
    const auto& m = app.menu();
    const auto actions = select_pointer_.take();
    if (show_replays_) {
        if (replay_tools_.clicked(actions, 1) || m.pressed(PadButton::Triangle) || m.pressed(PadButton::Circle)) show_replays_ = false;
        else if (const int i = replay_list_.update(m, actions, m.dt(), int(replay_files_.size())); i >= 0)
            load_replay_file(app, replay_files_[size_t(i)]);
        return;
    }
    prepare_lists();
    switch (drive_lists_.update(app.window(), m, actions, m.dt(), course_sel_, car_sel_, true)) {
    case DriveLists::Result::Back: return app.pop();
    case DriveLists::Result::Gearbox: controls_.config().automatic = !controls_.config().automatic; break;
    case DriveLists::Result::Replays:
        replay_files_ = list_replays(replay_dir(app));
        replay_list_.reset();
        show_replays_ = true;
        break;
    case DriveLists::Result::Drive: start(app); break;
    case DriveLists::Result::None: break;
    }
}

bool RaceScreen::select_entries(const std::string& course, const std::string& car) {
    int ci = -1, ki = -1;
    for (size_t i = 0; i < courses_.size(); ++i)
        if (courses_[i].label == course) ci = int(i);
    for (size_t i = 0; i < cars_.size(); ++i)
        if (cars_[i].label == car) ki = int(i);
    // A replay of a course the list leaves out: arcade Time Trial 06 runs on a licence layout (L_apricot2), which the
    // live run added to the list from its event (resolve_launch) and a replay has to add the same way.
    if (ci < 0 && app_ && app_->vfs() && !course_file_path(*app_->vfs(), course).empty()) {
        ci = int(courses_.size());
        courses_.push_back({course, course});
    }
    if (ci < 0 || ki < 0) return false;
    course_sel_ = ci, car_sel_ = ki;
    return true;
}

void RaceScreen::load_replay_file(App& app, const ReplayFile& f) {
    try {
        std::optional<Bytes> b = read_host_file(f.path);
        if (!b) throw FormatError("cannot read " + f.path);
        Replay r = Replay::parse(*b);
        if (!select_entries(r.course, r.car)) throw FormatError("unknown course or car: " + r.course + " / " + r.car);
        preset_.paint = r.paint;
        show_replays_ = false;
        drive_lists_.open(course_sel_, car_sel_);
        start(app, &r);
    } catch (const std::exception& e) {
        error_ = e.what();
        show_replays_ = false;
    }
}

void RaceScreen::render_select(App&, Ui& ui) {
    if (show_replays_) {
        UiRect body = menu_body(ui);
        if (!error_.empty()) body = menu_message(ui, body, error_, true);
        replay_tools_.header(ui, "Saved replays", "", 1);
        replay_list_.draw(ui, body, int(replay_files_.size()), [&](int i, UiRect r, bool selected, bool held) {
            menu_row(ui, r, replay_files_[size_t(i)].name, "Watch  >", selected, false, true, held);
        });
        if (replay_files_.empty()) menu_note(ui, body, "No saved replays. Save a replay from the pause menu.");
        menu_footer(ui, "{Cross} Watch   {Circle} Back");
        return;
    }
    prepare_lists();
    drive_lists_.draw(ui, error_, controls_.config().automatic);
}

} // namespace gt3r::race_screen
