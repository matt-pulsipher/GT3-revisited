#include "app/screen_race_impl.h"

#include "game/gt3_achievements.h"
#include "sim/exact/race.h"

namespace gt3r::race_screen {

void RaceScreen::achievement_frame(App& app, bool grid) const {
    auto* memory = app.achievements.memory();
    if (!memory || !app.disc() || !from_menu_ || online_ || editor_ || seeking_ || logger_mode_ || own_field() ||
        launch_.request.practice || preset_.autodrive || preset_.demo_drive || !preset_.script.empty() ||
        preset_.line_pace > 0 || (!grid && !live_view())) return;
    const auto* field = exact_field();
    if (!field || !track_ || !vehicle_) return;
    const auto* setup = exact_setup_of(*field);
    const auto* race = exact_race_of(*field);
    if (!setup || !race || setup->entries.empty() || (!grid && setup->replay)) return;
    const auto& rq = launch_.request;
    const auto& event = !license_event_.empty() ? license_event_ : !race_event_.empty() ? race_event_ :
                        !solo_event_.empty() ? solo_event_ : !rq.event.empty() ? rq.event : rq.race_code;
    game::AchievementRace frame{event, courses_[size_t(course_sel_)].label, *setup, race->cars(), race->flow()};
    const auto& model = launch_model_.empty() ? cars_[size_t(car_sel_)].model : launch_model_;
    frame.paint = colors_.id_at(model, drawn_paints_.empty() ? preset_.paint : drawn_paints_[0]);
    if (rq.mode == "single_race" || rq.mode == "free_run" || rq.mode == "time_trial") frame.arcade_garage = rq.garage_car;
    frame.championship = championship();
    frame.grid = grid;
    frame.license = !license_event_.empty();
    if (frame.license && best_license_ && rq.mode == "go_license") {
        frame.license_slot = game::GtMode::license_test_slot(license_event_);
        frame.best_medal = best_license_->medal;
    }
    frame.finished = finished_;
    frame.mph = imperial_;
    frame.position = finished_ ? finish_position_ : field_ ? field_->player_position() : 1;
    frame.laps = race_laps_;
    frame.completed = track_->laps_completed();
    frame.lap_time = track_->current_lap_time(field_ ? field_->race_time() : race_time_);
    frame.last_lap = track_->last_lap_time();
    frame.since_finish = finish_wait_;
    frame.speed_kmh = vehicle_->state().speed_kmh;
    auto* session = game::gt_mode_session();
    game::gt3_race(*memory, app.disc()->info().region, session ? &session->gt().state() : nullptr, frame);
    app.achievements.frame();
}

} // namespace gt3r::race_screen
