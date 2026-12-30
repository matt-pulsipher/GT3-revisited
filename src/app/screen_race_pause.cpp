// The pause window: GT3's pause / retry / replay pause (PauseMenu, REPLAY OPTIONS) and
// our longer list behind Select; online the race goes on behind it.
// (Race screen code map: docs/dev/RACE.md.)

#include "app/screen_race_impl.h"
#include "app/suspend_ux.h"
#include "menu/menu_renderer.h"
#include "race/suspend_modes.h"
#include "race/suspend_paint.h"

#include <chrono>

namespace gt3r::race_screen {

bool RaceScreen::suspend_capture_eligible() const {
    if (!from_menu_ || stage_ != Stage::Drive || !paused_ || finished_ || exit_transition_ >= 0) return false;
    if (replaying_ || online_ || two_player_ || demo_ || attract_ || preview_ || race_preview_ || theater_ || analysis_ ||
        !theater_demo_.empty() || logger_mode_ || editor_ || backdrop_ || benchmark_)
        return false;
    const race::suspend::UiKind launch_kind = race::suspend::ui_kind_for_launch_mode(launch_.request.mode);
    if (!race::suspend::supported_ui_kind(launch_kind)) return false;
    // GT Mode's machine tests last seconds and are not suspended; Quick race's are.
    if (launch_.request.mode == "go_machine_test" && !launch_.request.practice) return false;
    const RaceField* f = exact_field();
    const sim::exact::ExactRace* er = f ? race::exact_race_of(*f) : nullptr;
    if (!er || !race::exact_suspendable(*f)) return false;
    const race::suspend::UiKind conductor_kind = race::suspend::ui_kind_for_conductor(er->kind());
    using UiKind = race::suspend::UiKind;
    switch (launch_kind) {
    case UiKind::GtRace: return conductor_kind == UiKind::SingleRace || conductor_kind == UiKind::GtRace;
    case UiKind::GtFreeRun: return conductor_kind == UiKind::FreeRun;
    case UiKind::License: return conductor_kind == UiKind::License;
    default: return conductor_kind == launch_kind;
    }
}

RaceScreen::SuspendWriteOutcome RaceScreen::write_suspend_checkpoint(App& app, race::suspend::SaveKind kind) {
    SuspendWriteOutcome out;
    const bool background = kind == race::suspend::SaveKind::Background;
    suspend_writing_ = true;
    struct Guard {
        bool& v;
        ~Guard() { v = false; }
    } guard{suspend_writing_};
    RaceField* f = exact_field();
    const sim::exact::ExactRace* er = race::exact_race_of(*f);
    std::shared_ptr<const sim::exact::RaceRecord> rec = race::exact_recording(*f);
    if (!er || !rec || sim::exact::race_hash(*er) != rec->final_hash) {
        LOG_WARN("Suspend: capture boundary hash mismatch");
        return out;
    }
    const race::suspend::SuspendSaves saves = suspend_saves();
    const race::suspend::CheckpointStore& store = saves.store(kind);
    const std::optional<u64> generation = store.next_generation();
    if (!generation) {
        LOG_WARN("Suspend: checkpoint generation is outside the valid range");
        return out;
    }
    out.generation = *generation;
    race::suspend::WriteMetadata meta;
    meta.identity = suspend_ux::identity(app, *exact_data_, rec->data);
    meta.player_car_label = car_.label;
    meta.player_entry_index = 0;
    meta.event_label = solo_event_.empty() ? race_event_ : solo_event_;
    if (!meta.event_label.empty())
        if (const data::Event* ev = db_.event(meta.event_label)) meta.event_record_fingerprint = record_hash(ev->bytes);
    meta.course_content_fingerprint = er->course().file_hash;
    meta.creation_reason = background ? 2 : 1;
    meta.generation = *generation;
    meta.compression_codec = background ? suspend_ux::background_compression_codec() : suspend_ux::manual_compression_codec();
    meta.compression_level = background ? suspend_ux::background_compression_level() : suspend_ux::manual_compression_level();
    meta.resume.display_title = race::suspend::ui_kind_name(race::suspend::ui_kind_for_launch_mode(launch_.request.mode));
    const text::JisTable* jis = hud_.fonts().jis();
    const std::string course_game_text = !course_name_.empty()                    ? course_name_
                                         : size_t(course_sel_) < courses_.size() ? courses_[size_t(course_sel_)].name
                                                                                 : std::string();
    meta.resume.course_display_label = suspend_ux::suspend_display_text(course_game_text, jis);
    meta.resume.player_car_display_label = suspend_ux::suspend_display_text(car_.name.empty() ? car_.label : car_.name, jis);
    meta.resume.race_elapsed_ms = u64(std::max(0.0, field_ ? field_->race_time() : race_time_) * 1000.0 + 0.5);
    meta.resume.origin = meta.creation_reason;
    meta.resume.run_id = run_id_ ? run_id_ : race::suspend::new_run_id();
    meta.resume.camera_view = u8(camera_.mode());
    meta.resume.gearbox_ui = controls_.config().automatic ? 0 : 1;
    meta.paint.emplace();
    meta.paint->entries = race::suspend::make_paint_rows(db_, colors_, *rec, meta.player_entry_index, preset_.paint,
                                                         visible_paints_);
    race::suspend::ShellState shell;
    shell.pre_race_free_practice = free_run_;
    shell.practice_best = practice_best_;
    shell.practice_entry_best = practice_entry_best_;
    shell.practice_grid = practice_grid_;
    if (best_license_) {
        shell.license_best_valid = true;
        shell.license_best_medal = int(best_license_->medal);
        shell.license_best_time = best_license_->time;
    }
    shell.shuffle_grid_seed = shuffle_grid_seed_;
    shell.run_recorded = run_recorded_;
    shell.any_run_recorded = any_run_recorded_;
    shell.field_opponents = race_opponents_;
    if (race_opponent_color_ids_.size() == race_opponents_.size()) shell.field_colors = race_opponent_color_ids_;
    shell.run_condition = run_condition_;
    shell.lap_times = lap_times_;
    shell.lap_begin_step = lap_begin_tick_, shell.lap_steps = lap_ticks_;
    if (const race::Replay& r = recorder_.replay(); r.best_lap > 0) shell.best_lap_begin = r.best_lap_begin, shell.best_lap_end = r.best_lap_end;
    shell.clock = race_time_, shell.license_start = license_clock_start_, shell.flying_go = flying_go_t_;
    shell.trip_m = odometer_m_, shell.opponent_trips_m = opp_trip_m_;
    shell.top_speed_kmh = top_speed_kmh_, shell.hud_top_kmh = hud_top_kmh_;
    // The visit's best run and ghost, for the runs after this one. (A free run's ghost is its race's own.)
    shell.best_run_time = best_run_time_, shell.ghost_time = ghost_record_ ? ghost_time_ : -1;
    for (size_t k = 0; k < best_splits_.best_splits().size(); ++k) shell.session_best_ms[k] = s32(best_splits_.best_splits()[k]);
    shell.session_best_ms[4] = s32(best_splits_.best_lap()), shell.session_best_ms[5] = s32(session_best_ms_);
    if (best_run_replay_) meta.best_run = best_run_replay_->serialize();
    if (ghost_record_ && (!best_run_replay_ || ghost_record_ != best_run_record_)) meta.ghost = ghost_record_->serialize();
    meta.launch = race::suspend::launch_metadata_from_request(launch_.request, shell);
    // The arcade's records of this visit's earlier runs, which its menus save with the result: kept now, as the app may be
    // closed. (GT Mode's are in the state its save stores.)
    if (!launch_.request.practice && any_run_recorded_ && launch_.request.mode.rfind("go_", 0) != 0) game::save_arcade_records();
    if (race::suspend::career_launch(launch_.request)) {
        std::string error;
        if (!race::suspend::fill_career_capture(*meta.launch, launch_.request, &error)) {
            LOG_INFO("Suspend: the game in progress cannot be kept with the race: %s", error.c_str());
            out.problem = "Save your game once before suspending a race.";
            return out;
        }
    }
    try {
        const auto t0 = std::chrono::steady_clock::now();
        const Bytes bytes = race::suspend::write_checkpoint(*er, *rec, meta);
        const auto t1 = std::chrono::steady_clock::now();
        out.bytes = bytes.size();
        std::string error;
        out.written = store.write(bytes, &error);
        const auto t2 = std::chrono::steady_clock::now();
        out.encode_ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
        out.write_ms = std::chrono::duration<double, std::milli>(t2 - t1).count();
        if (out.written) run_id_ = meta.resume.run_id;
        else LOG_WARN("Suspend: slot write failed: %s", error.c_str());
        if (out.written && !background) saves.remove_background_of(run_id_); // (an earlier moment of this run)
    } catch (const std::exception& e) {
        LOG_WARN("Suspend: checkpoint encode failed: %s", e.what());
    }
    return out;
}

void RaceScreen::suspend_race(App& app) {
    if (suspend_writing_) return;
    if (!suspend_capture_eligible()) {
        toast("This race cannot be suspended here.");
        return;
    }
    if (!suspend_confirm_ && suspend_saves().manual_holds_other(run_id_)) {
        suspend_confirm_ = true; // (the list asks: pause_items)
        suspend_from_window_ = !pause_more_;
        show_pause_more();
        return;
    }
    suspend_confirm_ = false;
    const SuspendWriteOutcome out = write_suspend_checkpoint(app, race::suspend::SaveKind::Manual);
    if (suspend_ux::manual_capture_result_action(out.written) == suspend_ux::ManualCaptureResultAction::StayPaused) {
        toast(out.problem.empty() ? "The race could not be saved." : out.problem);
        return;
    }
    toast("Race suspended.");
    LOG_INFO("Suspend: manual checkpoint generation %llu written (%zu bytes, encode %.1f ms, write %.1f ms)",
             (unsigned long long)out.generation, out.bytes, out.encode_ms, out.write_ms);
    paused_ = false;
    pause_more_ = false;
    begin_exit_transition(ExitThen::Suspend);
}

// The other suspended race stays: back to where SUSPEND was chosen.
void RaceScreen::keep_suspended() {
    suspend_confirm_ = false, pause_sel_ = 0;
    pause_rows_.reset();
    if (suspend_from_window_) pause_more_ = false;
}

void RaceScreen::suspend_for_background(App& app) {
    // Quiet, inside the event itself: no message and no exit, the player is leaving the game. A failure only logs and
    // never destroys the save before it (the store writes beside it, then renames).
    const SuspendWriteOutcome out = write_suspend_checkpoint(app, race::suspend::SaveKind::Background);
    if (out.written)
        LOG_INFO("Suspend: background checkpoint generation %llu written (%zu bytes, encode %.1f ms, write %.1f ms)",
                 (unsigned long long)out.generation, out.bytes, out.encode_ms, out.write_ms);
    else
        LOG_WARN("Suspend: background capture failed");
}

namespace {
constexpr const char* kReplaceSuspended = "Replace the suspended race";
constexpr const char* kKeepSuspended = "Back";
} // namespace

std::vector<std::string> RaceScreen::pause_items() const {
    if (suspend_confirm_) return {kKeepSuspended, kReplaceSuspended};
    const char* exit = from_menu_ ? "Exit to menu" : "Exit to selection";
    // A Replay Theater replay only plays: no saving (it is a saved file already), no driving,
    // and its exit goes back to the theater.
    if (replaying_) {
        std::vector<std::string> v{"Resume replay", "Restart replay", "Camera"};
        if (scrub_allowed()) v.push_back("Step through replay");
        if (photo_allowed()) v.insert(v.end(), {"Photo mode", "Video export"});
        if (ss_offered_ && photo_allowed()) v.push_back(ss_item());
        if (theater_) v.push_back("Exit to theater");
        else v.insert(v.end(), {"Save replay", "Stop replay (drive)", exit});
        return v;
    }
    // Online the race goes on behind the menu: nothing that restarts, replays or leaves the
    // race's time (retiring returns to the lobby).
    if (online_) return {"Resume", "Camera", "Gearbox", "Retire (back to lobby)"};
    std::vector<std::string> v{"Resume", "Restart", "Watch replay", "Save replay", "Camera"};
    if (suspend_capture_eligible()) v.push_back(suspend_ux::manual_capture_menu_item());
    if (photo_allowed()) v.push_back("Photo mode");
    v.insert(v.end(), {"Gearbox", exit});
    return v;
}

// GT3's pause window for this run (presentation §E): time trials,
// licence tests and machine tests have RETRY (RacePauseWithRetry), races / free runs /
// 2P do not (RacePause), replays have REPLAY OPTIONS (ReplayPause).
PauseMenu::Kind RaceScreen::pause_kind() const {
    if (replaying_ || demo_replay()) return PauseMenu::Kind::Replay;
    bool machine = from_menu_ && launch_.request.mode == "go_machine_test";
    bool time_trial = !field_ && !two_player_ && !free_run_ && race_laps_ > 0;
    return !license_event_.empty() || machine || time_trial ? PauseMenu::Kind::Retry : PauseMenu::Kind::Race;
}

void RaceScreen::open_pause(App& app) {
    paused_ = true;
    pause_sel_ = 0;
    pause_more_ = suspend_confirm_ = false;
    pause_confirm_ = {};
    pause_options_ = pause_photo_ = pause_back_ = {};
    song_panel_ = {};
    menu_pointer_.clear();
    pause_song_hold_ = {}; // L1 / R1 repeat only after a press on this pause screen
    if (!pause_loaded_) pause_loaded_ = true, pause_menu_.load(*app.vfs(), app.renderer(), hud_.fonts(), lang_);
    // A run that set a record keeps RETRY greyed out until the next run (presentation §E3).
    pause_menu_.set_retry_enabled(!retry_locked_);
    pause_menu_.set_suspend_offered(suspend_capture_eligible());
    pause_menu_.open(pause_kind());
    silence(app);
}

void RaceScreen::show_pause_more() {
    pause_more_ = true;
    pause_sel_ = 0;
    pause_rows_.reset();
    pause_confirm_ = {};
    menu_pointer_.clear();
}

void RaceScreen::update_pause(App& app, double dt) {
    if (menu_pointer(app)) return;
    const MenuInput& m = app.menu();
    // Ours: L1 / R1 skip the race song shown at the bottom (draw_song); the paused music stays
    // silent until the race goes on.
    // Held, they keep skipping (SongSkipHold).
    if (!replay_opts_open_ && app.show_song()) {
        const int pressed = m.pressed(PadButton::R1) ? 1 : m.pressed(PadButton::L1) ? -1 : 0;
        const int held = pressed ? pressed : m.held(PadButton::R1) ? 1 : m.held(PadButton::L1) ? -1 : 0;
        if (int dir = pause_song_hold_.update(pressed, held, dt)) skip_song(app, dir);
    } else {
        pause_song_hold_ = {};
    }
    if (replay_opts_open_) {
        // REPLAY OPTIONS: 60 Hz ticks; each applied change takes effect (and is stored) at once.
        replay_opts_acc_ += dt;
        while (replay_opts_open_ && replay_opts_acc_ >= 1.0 / 60.0) {
            replay_opts_acc_ -= 1.0 / 60.0;
            bool open = replay_opts_.tick(menu_keys(app.input().pad(0)));
            for (const std::string& se : replay_opts_.take_sounds()) quick_sounds_.play(app.audio().voices(), se);
            if (replay_opts_.changed()) apply_replay_settings(app, replay_opts_.settings());
            if (!open) {
                replay_opts_open_ = false;
                pause_menu_.set_cursor(2); // back on REPLAY OPTIONS
            }
        }
        return;
    }
    if (!pause_more_) {
        // Select: our longer list (restart, replays, camera, gearbox, save); a theater replay
        // has its own shorter one (pause_items). Not in a demonstration nor the Analyzer.
        if (m.pressed(PadButton::Select) && pause_more_allowed()) {
            show_pause_more();
            return;
        }
        // R3 (ours): photo mode straight from GT3's window; Circle there comes back to it.
        if (m.pressed(PadButton::R3) && photo_allowed()) {
            open_photo(app);
            return;
        }
        if (!quick_sounds_tried_) {
            quick_sounds_tried_ = true;
            quick_sounds_.load(*app.vfs());
            quick_sounds_.set_enabled(menu::flow::option_value(&app.config(), "menu_se") != "off");
        }
        PauseMenu::Result r = pause_menu_.update(menu_keys(app.input().pad(0)), dt);
        for (const std::string& se : pause_menu_.take_sounds()) quick_sounds_.play(app.audio().voices(), se);
        pause_result(app, r);
        return;
    }
    std::vector<std::string> items = pause_items();
    int k = int(items.size());
    if (int d = m.vertical()) {
        pause_sel_ = (pause_sel_ + d + k) % k;
        pause_rows_.focus(pause_sel_);
    }
    if (suspend_confirm_ && (m.pressed(PadButton::Circle) || m.pressed(PadButton::Triangle))) {
        keep_suspended();
        return;
    }
    if (m.pressed(PadButton::Circle) || (!replaying_ && m.pressed(PadButton::Triangle))) {
        if (!(replaying_ && player_.done())) paused_ = false;
        return;
    }
    if (m.pressed(PadButton::Cross)) pause_more_choose(app);
}

void RaceScreen::pause_result(App& app, PauseMenu::Result r) {
    switch (r) {
    case PauseMenu::Result::None: break;
    case PauseMenu::Result::Continue:
        if (!(replaying_ && player_.done())) paused_ = false;
        break;
    case PauseMenu::Result::Retry: // the run again from its start (presentation §E retry)
        paused_ = false;
        // GT3 tears the race down and sets it up again: the paused music stops (music §2.4) and
        // the new run starts its own cues (resumed, a fail jingle played over the whole retry).
        if (online_) toast("Online races cannot be restarted");
        else music_.stop(app.audio()), restart();
        break;
    case PauseMenu::Result::ReplayOptions: // GT3's REPLAY OPTIONS panel (replay_panel1/2.pmb)
        if (!replay_opts_loaded_)
            replay_opts_loaded_ = true, replay_opts_.load(*app.vfs(), app.renderer(), hud_.fonts(), lang_);
        replay_opts_.open(replay_settings_, two_player_);
        replay_opts_open_ = true;
        replay_opts_acc_ = 0;
        break;
    case PauseMenu::Result::Suspend: suspend_race(app); break;
    case PauseMenu::Result::Exit:
        paused_ = false;
        if (theater_) leave(app);
        else if (replaying_) end_replay(app); // at once: the transition, then the menu
        else if (demo_) begin_exit_transition(ExitThen::Menu); // the demonstration: as a replay's
        else if (attract_ || online_) leave(app);
        else pause_exit(); // the run ends (GT3's loader transition), or it is its finish
        break;
    }
}

void RaceScreen::pause_more_choose(App& app) {
    std::vector<std::string> items = pause_items();
    const std::string& it = items[size_t(pause_sel_)];
    // A run started over from here ends the paused run's music, as RETRY does (above).
    if (it == "Restart" || it == "Restart replay" || it == "Stop replay (drive)") music_.stop(app.audio());
    if (it == "Resume" || it == "Resume replay") {
        if (!(replaying_ && player_.done())) paused_ = false;
    } else if (it == "Restart") {
        // The run starts over from its start (RETRY's twin): a fresh draw at every race start (Shuffle grid).
        shuffle_grid_seed_.reset();
        restart();
    } else if (it == "Restart replay") {
        start_playback(Replay(replay_));
    } else if (it == "Watch replay") {
        watch_replay();
    } else if (it == "Save replay") {
        save_current_replay();
    } else if (it == suspend_ux::manual_capture_menu_item() || it == kReplaceSuspended) {
        suspend_race(app);
    } else if (it == kKeepSuspended) {
        keep_suspended();
    } else if (it == "Camera") {
        next_view(camera_, 0);
    } else if (it == "Step through replay") {
        paused_ = false;
        scrubber_.transport().set_paused(true);
    } else if (it == "Photo mode") {
        open_photo(app);
    } else if (it == "Video export") {
        open_export_setup(app);
    } else if (it.rfind("Replay picture", 0) == 0) {
        set_super_sampled(app, ss_size() + 1 >= kSsSizeCount ? -1 : ss_size() + 1); // (Standard, Film 448p, Film 720p, Standard ...)
    } else if (it == "Gearbox") {
        controls_.config().automatic = !controls_.config().automatic;
    } else if (it == "Stop replay (drive)") {
        stop_playback();
    } else if (it == "Exit to selection" || it == "Exit to menu" || it == "Exit to theater" ||
               it == "Retire (back to lobby)") {
        leave(app);
    }
}

// Original menus take their own pointer input. Revisited tools own the
// entire contact through release, including when it moves over the game.
bool RaceScreen::menu_pointer(App& app) {
    using K = PointerInput::Action::Kind;
    const SDL_FRect f = menu_frame_;
    const auto actions = menu_pointer_.take();
    if (paused_ && !replay_opts_open_ && !photo_) {
        if (pause_confirm_.active()) {
            if (pause_confirm_.update(app.menu(), actions)) pause_more_choose(app);
            return true;
        }
        for (const auto& a : actions) {
            if (a.kind == K::Back && pause_more_) {
                if (suspend_confirm_) keep_suspended();
                else pause_more_ = false;
                return true;
            }
            if (a.kind != K::Click) continue;
            if (pause_more_ && pause_back_.contains(a.x, a.y)) {
                if (suspend_confirm_) keep_suspended();
                else pause_more_ = false;
                return true;
            }
            if (!pause_more_ && pause_more_allowed() && pause_options_.contains(a.x, a.y)) {
                show_pause_more();
                return true;
            }
            if (!pause_more_ && photo_allowed() && pause_photo_.contains(a.x, a.y)) {
                open_photo(app);
                return true;
            }
            const auto& song = song_panel_;
            if (song.w > 0 && a.y >= song.y && a.y < song.y + song.h) {
                if (a.x >= song.x && a.x < song.x + song.side) { skip_song(app, -1); return true; }
                if (a.x < song.x + song.w && a.x >= song.x + song.w - song.side) { skip_song(app, 1); return true; }
            }
        }
        if (pause_more_) {
            const auto items = pause_items();
            const int row = pause_rows_.update({}, actions, app.menu().dt(), int(items.size()));
            if (row < 0) return false;
            pause_sel_ = row;
            const std::string& item = items[size_t(row)];
            if (item == "Restart") pause_confirm_.ask("Restart race?", "Progress in the current run will be lost.", "Restart");
            else if (!replaying_ && (item.starts_with("Exit to ") || item.starts_with("Retire")))
                pause_confirm_.ask("Leave race?", item, online_ ? "Retire" : "Leave");
            else pause_more_choose(app);
            return true;
        }
    }
    for (const PointerInput::Action& a : actions) {
        if ((a.kind != K::Hover && a.kind != K::Click) || f.w <= 0 || f.h <= 0) continue;
        const bool tap = a.kind == K::Click;
        const float mx = (a.x - f.x) * 640.0f / f.w, my = 448.0f - (a.y - f.y) * 448.0f / f.h; // menu units, y up
        if (paused_ && photo_) return false; // (the pad only)
        if (paused_ && replay_opts_open_) {
            const bool vertical = !split_horizontal(app);
            if (tap) replay_opts_.tap(mx, my, vertical);
            else replay_opts_.hover(mx, my, vertical);
        } else if (paused_ && !pause_more_) {
            if (!tap) {
                pause_menu_.hover(mx, my);
            } else if (PauseMenu::Result r = pause_menu_.tap(mx, my); r != PauseMenu::Result::None) {
                for (const std::string& se : pause_menu_.take_sounds()) quick_sounds_.play(app.audio().voices(), se);
                pause_result(app, r);
                return true;
            }
        } else if (quick_ && panel_ == Panel::None) {
            if (tap) quick_menu_.tap(mx, my);
            else quick_menu_.hover(mx, my);
        } else if (quick_ && panel_ == Panel::Records) {
            if (tap) {
                panel_ = Panel::None;
                return true;
            }
        } else if (quick_ && (panel_ == Panel::Options || panel_ == Panel::Settings)) {
            const int i = option_list_row(option_rows().size(), a.x, a.y, f);
            if (i < 0) continue;
            if (tap && i == panel_sel_) change_option(app, i, 1);
            else panel_sel_ = i;
        }
    }
    return false;
}

// Online the pause window does not pause: say so above it.
void RaceScreen::online_pause_note(Ui& ui) {
    if (!online_) return;
    const char* note = "Online: the race goes on, your car has no input";
    float w = ui.text_width(note);
    ui.text(ui.width() / 2 - w / 2, 40, note, colors::kAccent);
}

// The pause windows' full-screen dim beside their 4:3 frame on a wide screen, meeting the window's own
// dim (clipped to whole pixels) without a doubled or a missing column (menu::beside_clip, issue 849).
void RaceScreen::dim_beside_menu(Ui& ui, const SDL_FRect& dst) {
    const float W = ui.width(), H = ui.height();
    const menu::BesideClip side = menu::beside_clip(dst, menu::render_pixel_scale_x(ui.renderer()));
    const Color dim{0, 0, 0, 126};
    if (side.left > 0) ui.fill(0, 0, side.left, H, dim);
    if (side.right < W) ui.fill(side.right, 0, W - side.right, H, dim);
}

void RaceScreen::render_pause(Ui& ui) {
    const float W = ui.width(), H = ui.height();
    const UiRect pic = ui.picture43();
    if (replay_opts_open_) {
        SDL_FRect dst = original_res_ ? frame_rect_ : SDL_FRect{pic.x, pic.y, pic.w, pic.h};
        menu_frame_ = dst;
        dim_beside_menu(ui, dst); // panel_bg1 reaches past the 4:3 frame (860 wide)
        replay_opts_.draw(dst, !app_ || !split_horizontal(*app_));
        return;
    }
    if (!pause_more_) {
        if (pause_menu_.loaded(pause_menu_.kind())) {
            SDL_FRect dst = original_res_ ? frame_rect_ : SDL_FRect{pic.x, pic.y, pic.w, pic.h};
            menu_frame_ = dst;
            // The window's full-screen dim (pmb "bg1") also covers the picture outside the
            // 4:3 frame on wide screens.
            dim_beside_menu(ui, dst);
            pause_menu_.draw(ui.renderer(), dst);
            online_pause_note(ui);
        } else if (replaying_) {
            hud_.draw_replay_pause(ui.renderer(), pause_menu_.cursor(), original_res_ ? &frame_rect_ : nullptr, original_res_);
        } else {
            hud_.draw_pause(ui.renderer(), pause_menu_.cursor(), original_res_ ? &frame_rect_ : nullptr, original_res_);
            online_pause_note(ui);
        }
        pause_options_ = pause_photo_ = {};
        float right = ui.safe().right() - 5;
        auto tool = [&](UiRect& r, std::string_view label, float width) {
            right -= width;
            r = {right, ui.safe().y + 3, width, ui.touch() ? 46.0f : 31.0f};
            menu_button(ui, r, label);
            ui.touch_first(r);
            right -= 4;
        };
        if (pause_more_allowed()) tool(pause_options_, ui.touch() ? "More options" : "{Select} More options", ui.touch() ? 104 : 140);
        if (photo_allowed()) tool(pause_photo_, ui.touch() ? "Photo" : "{R3} Photo", ui.touch() ? 74 : 92);
        draw_song(ui, true);
        return;
    }
    const auto items = pause_items();
    const auto& p = ui.palette();
    const UiRect safe = ui.safe();
    const float w = std::min(376.0f, safe.w - 12), x = safe.x + (safe.w - w) / 2;
    const float header = ui.touch() ? 48 : 36, pitch = ui.touch() ? 46 : 26;
    const float foot = app_ && app_->show_song() ? (ui.touch() ? 48 : 40) : 0;
    const float h = std::min(safe.h - 10 - foot, header + float(items.size()) * pitch);
    const float y = safe.y + (safe.h - h - foot) / 2;
    ui.fill(0, 0, W, H, Color{0,0,0,136});
    ui.gradient({x, y, w, header}, p.chrome, p.panel);
    const char* title = suspend_confirm_ ? "Another race is suspended"
                      : replaying_ ? (player_.done() ? "End of replay" : "Replay paused") : online_ ? "Race in progress" : "Paused";
    ui.label({x + 12, y, w - 98, header}, title, 19, p.ink, 0, FontFace::Title);
    pause_back_ = {x + w - 82, y, 78, header};
    menu_button(ui, pause_back_, suspend_confirm_ ? "Cancel" : "Back");
    pause_rows_.draw(ui, {x, y + header, w, h - header}, int(items.size()), [&](int i, UiRect r, bool selected, bool held) {
        const auto& name = items[size_t(i)];
        const std::string value = name == "Camera" ? camera_.view_name() :
                                  name == "Gearbox" ? controls_.config().automatic ? "Automatic" : "Manual" : "";
        menu_row(ui, r, name, value, selected, true, true, held);
    }, true, pitch);
    draw_song(ui, true, y + h + 4);
    pause_confirm_.draw(ui);
}

namespace {

// |<< or >>| (Previous / Next), `h` units high, centred on (cx, cy).
void skip_icon(Ui& ui, float cx, float cy, float h, bool next, Color c) {
    const float tw = h * 0.55f, bw = std::max(1.0f, h * 0.16f), left = cx - (2 * tw + bw) / 2;
    auto x = [&](float v) { return next ? v : 2 * cx - v; };
    const SDL_FColor fc{c.r / 255.0f, c.g / 255.0f, c.b / 255.0f, c.a / 255.0f};
    for (int i = 0; i < 2; ++i) {
        const float back = left + float(i) * tw;
        const SDL_Vertex v[3] = {{{x(back + tw), cy}, fc, {0, 0}}, {{x(back), cy - h / 2}, fc, {0, 0}}, {{x(back), cy + h / 2}, fc, {0, 0}}};
        SDL_RenderGeometry(ui.renderer(), nullptr, v, 3, nullptr, 0);
    }
    const float bar = x(left + 2 * tw);
    ui.fill(next ? bar : bar - bw, cy - h / 2, bw, h, c);
}

} // namespace

void RaceScreen::draw_song(Ui& ui, bool controls, float min_top, bool always) {
    song_panel_ = {};
    if (!app_ || (!app_->show_song() && !always)) return;
    const std::optional<RaceMusic::SongInfo> song = music_.now_playing(app_->audio());
    if (!song) return;
    const float W = ui.width(), H = ui.height();
    const std::string prev = controls && !ui.touch() ? Ui::expand_prompts("{L1}") : "";
    const std::string next = controls && !ui.touch() ? Ui::expand_prompts("{R1}") : "";
    // The hints' width beside the song: "<button>  |<<  Previous" each side.
    const float side = controls ? std::ceil(std::max(Ui::text_width(prev + "  Previous"), Ui::text_width("Next  " + next))) + 22 : 0;
    const float text_w = std::max(Ui::text_width(song->title), Ui::text_width(song->artist));
    const float pw = std::min(W - 24, std::max(controls ? 300.0f : 160.0f, std::ceil(text_w) + 2 * side + 32));
    // Under the pause window (GT3's sit around the middle), clear of the HUD's gauges; after a
    // skip while driving, at the top, under the rear-view mirror's place.
    const float ph = controls && ui.touch() ? 44.0f : song->artist.empty() ? 22.0f : 32.0f, px = std::floor((W - pw) / 2);
    const float py = std::floor(std::min(std::max(controls ? H * 0.58f : H * 0.2f, min_top), H - ph - 4));
    if (controls) {
        song_panel_ = {px, py, pw, ph, side};
        ui.touch_first({px, py, side, ph});
        ui.touch_first({px + pw - side, py, side, ph});
    }
    ui.fill_round(px, py, pw, ph, 6, Color{12, 14, 20, 215});
    ui.frame_round(px, py, pw, ph, 6, 1, Color{255, 255, 255, 40});
    const float mid = py + ph / 2, ty = std::floor(mid - Ui::kChar / 2.0f);
    if (controls) {
        const float lx = px + 10;
        ui.text(lx, ty, prev, colors::kAccent);
        const float ix = lx + Ui::text_width(prev) + 12;
        skip_icon(ui, ix, mid, 8, false, colors::kText);
        ui.text(ix + 10, ty, "Previous", colors::kDim);
        const float rx = px + pw - 10;
        ui.text_right(rx, ty, next, colors::kAccent);
        const float nx = rx - Ui::text_width(next) - 12;
        skip_icon(ui, nx, mid, 8, true, colors::kText);
        ui.text_right(nx - 10, ty, "Next", colors::kDim);
    }
    const float cw = pw - 2 * side - 16, cx = px + side + 8;
    if (song->artist.empty()) {
        ui.text_center_in(cx, cw, ty, Ui::elide(song->title, cw), colors::kText);
    } else {
        ui.text_center_in(cx, cw, mid - 11, Ui::elide(song->title, cw), colors::kText);
        ui.text_center_in(cx, cw, mid + 2, Ui::elide(song->artist, cw), colors::kDim);
    }
}

} // namespace gt3r::race_screen
