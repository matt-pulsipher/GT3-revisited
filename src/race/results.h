#pragma once

// End-of-race screens, as GT3 draws them (research summary in
// docs/dev/RACE.md "Results"):
//
// 1. ResultsOverlay: over the still-running race, from menu/<LANG>/result1.pmb
//    (page "result"): a "RACE RESULTS" title bar 5 s after the player
//    finishes, then one 600x36 rank bar per car (row i at 6.0 + 0.12 i s,
//    fading in and unrolling out of the bar above), then the "OFFICIAL TIMER
//    SEIKO" bar. Names and times in sw_16 at 87 %: the player's row
//    0xFFC800, others 0xCCCCCC; times "m'ss.mmm" for the winner, "+gap",
//    "+N lap(s)" or "Running...".
// 2. TimeTrialOverlay: 5 s after a time trial or machine test ends: its place in the
//    stored records ("1st".."12th", font rank) with a flickering "NEW RECORD" /
//    "RECORD TIME" / "RECORD SPEED", and "Lap" + the best lap (or the time to the
//    mark, or "Max Speed" + the top speed) at y 270.
// 3. QuickMenu: the icon menu page that follows (qm_arc_result1.pmb and the
//    2P / time-trial variants): items in a band, the focused item's help
//    layer, and the bound result list widgets (qm_list_car_name1..6 /
//    qm_list_time1..6).
//
// All three draw the 640x448 menu frame onto a 4:3 rectangle (`dst`).

#include "base/bytes.h"
#include "formats/menu/mbl.h"
#include "menu/flow/game_hooks.h"
#include "menu/flow/menu_controller.h"
#include "menu/flow/menu_set.h"
#include "menu/menu_renderer.h"
#include "menu/menu_scene.h"
#include "race/post_run.h"
#include "text/game_font.h"

#include <SDL3/SDL_render.h>

#include <algorithm>
#include <map>
#include <memory>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace gt3r {
class Vfs;
} // namespace gt3r

namespace gt3r::data {
class CarDatabase;
} // namespace gt3r::data

namespace gt3r::race {

struct ResultRow {
    std::string name; // game text (a database name; an online player's name encoded)
    std::string time; // time column text
    bool player = false;
    int car = 0;      // -1 player, -2 second player, >= 0 opponent index (for car icons)
    std::string points{}; // championship points column text (qm_pt<n>: "10 pts")
};

// A car's name on the race screens (results, quick menus, records, Analyzer, "Pitting in..."), as
// game text: the database's bytes, drawn with the game font as GT3 draws them (the JIS
// middle dot of "SKYLINE GT-R V\xA1\xA6spec(R34,J)" from the kanji font). `label` is a car, variant
// or arcade car label; the name is its car's Car::latin_name, with `full` its second string (car
// record +0xE6, "ALTO WORKS" + "SUZUKI SPORTS LIMITED(J)") as the race results overlay shows it;
// the quick menus show the name only (the reference captures). The label without a name.
std::string result_car_name(const data::CarDatabase& db, const std::string& label, bool full = false);

// Time column text for a car: winner total time, "+gap" on the same lap,
// "+N lap(s)" when lapped, "Running..." when not finished. Times in seconds.
std::string result_time_text(bool winner, bool finished, double time, double winner_time, int laps_behind);

// The pages of the results panel (result1.pmb's title bars): RACE RESULTS after every race, then
// in a championship round POINTS and TOTAL POINT.
enum class ResultPage { Results, Points, TotalPoints };

// What the panel shows of a page: its window's clock (`t`, seconds since it started: the race
// results' since the player finished, the points pages' since they opened), when its bars start
// (`delay`: the race results' title bar 5 s after the finish, the points pages' at once) and the
// fade-out of a page being closed (`alpha`).
struct ResultPanelView {
    ResultPage page = ResultPage::Results;
    double t = 0;
    double delay = 5.0;
    float alpha = 1;
};

// Championship points for a finishing place (0-based): the program's signed bytes 0x352D78 read by
// place (0x238A80; after them the program's data holds zeros, so places 7 and 8 score none).
// PAL 0x354710, NTSC-J 0x34CEF0: the same table. `table`: a mod event's own points by place (ours,
// game::GtMode::points_table: past its end none), empty = the program's.
int championship_points(int place, std::span<const int> table = {});
// A points cell of the panel ("%c%d" + "pt" under 2, else "pts"; NTSC-J "%c%d pt", 0x1B1830):
// `sign` '+' on the POINTS page, ' ' on TOTAL POINT. `lang` the game's language (JP: the NTSC-J text).
std::string result_points_text(char sign, int points, std::string_view lang = "US");
// TOTAL POINT's order (fn_00175790): the rows in finishing order, each with its points before the
// round (`before`, same order) plus its place's; sorted by that total, highest first, a tie in
// finishing order. Returns the row indices in panel order and fills `totals` by row.
std::vector<size_t> total_points_order(std::span<const int> before, std::vector<int>& totals, std::span<const int> table = {});

// When the results panel turns its pages and when the race ends (ResultArcade::vf9 0x174EF8,
// ResultChampionship::vf4 0x1753F8). Each page waits until its window is fully shown
// (ResultsOverlay::fully_shown_time); from then a timer runs while every car has finished (10 s on a
// championship round's RACE RESULTS and POINTS, 15 s otherwise and on TOTAL POINT, which always runs
// it), and confirm (Circle / Cross) or the timer's end moves on: in a championship round the page
// fades out over 0.5 s and the next one opens at once; after the last page the race ends.
class ResultPanelFlow {
public:
    static constexpr double kResultsDelay = 5.0, kFadeOut = 0.5;
    void reset(bool championship);
    // `now`: seconds since the player finished (60 Hz steps); `rows`: the panel's rows. True when
    // the race ends.
    bool update(double now, size_t rows, bool all_done, bool confirm);
    ResultPage page() const { return page_; }
    ResultPanelView view(double now) const;

private:
    bool championship_ = false;
    ResultPage page_ = ResultPage::Results;
    double page_start_ = 0;   // the page's window start (the race results': the finish)
    double close_start_ = -1; // the page's fade-out started (-1: not closing)
    double timer_ = 15.0;
    double last_ = 0;
    bool all_done_ = false; // every car has finished (kept once seen; TOTAL POINT sets it)
};

class ResultsOverlay {
public:
    bool load(const Vfs& vfs, SDL_Renderer* r, const std::string& lang = "US");
    // `view`: the page, its clock and fade (ResultPanelView); the rows' time column holds the
    // page's text (times, "+10pts", "10pts").
    // `icons`: when set, filled with each row's car-icon rectangle (UI units; empty while the row
    // is not shown) and the names move right to make room (the 2P panel's car pictures).
    void draw(SDL_Renderer* r, text::GameFonts& fonts, const std::vector<ResultRow>& rows, const ResultPanelView& view,
              const SDL_FRect& dst, std::vector<SDL_FRect>* icons = nullptr);
    // The race results at `t` seconds since the player finished.
    void draw(SDL_Renderer* r, text::GameFonts& fonts, const std::vector<ResultRow>& rows, double t, const SDL_FRect& dst,
              std::vector<SDL_FRect>* icons = nullptr) {
        draw(r, fonts, rows, ResultPanelView{ResultPage::Results, t}, dst, icons);
    }
    // The most rows the panel shows (a bigger field than GT3's: the first 7 and the player's, draw()).
    static constexpr size_t kShownRows = 8;
    // The window is fully shown (its last bar's fade done; fn_001B1DF0's ready time) at this clock.
    static double fully_shown_time(size_t rows, double delay = ResultPanelFlow::kResultsDelay) {
        return delay + 2.0 + 0.12 * double(std::min(rows, kShownRows));
    }

private:
    std::optional<menu::MenuScene> scene_;
    std::unique_ptr<menu::MenuRenderer> renderer_;
    std::vector<float> slide_; // per bar: current distance to the previous bar's centre
    bool drawer_set_ = false;
};

// The stored records a time trial or machine test is ranked in (presentation §B7): best
// first, 12 places.
constexpr int kRecordPlaces = 12;
// The run's place 0..11 in `table`: the first place that is empty or whose entry is not
// better than the run, so a tie ranks ahead of the stored entry; -1 when that would be past
// the 12th. Times rank the lowest first, the top-speed test's speeds the highest first.
int record_rank(const std::vector<double>& table, double value, bool higher_is_better = false);

// The session record (presentation §E3), checked when a time trial's lap, a 0-400 m /
// 0-1000 m machine test's goal or a judged licence test ends a run (not the top-speed test,
// not a licence FAIL): the player's car, not a replay or a demonstration, not a failed run,
// a time at or under the session's best lap before this one (whole ms; none yet counts; no
// stored record takes part). A record greys RETRY out until the next run starts unless the
// run's result is 0: a licence test slower than every target. `result`: licence tests 1..3
// the medal (gold..bronze), 0 none; every other run -2.
struct RecordFinish {
    bool player = true;       // the player's car finished
    bool replay = false;      // a replay or a demonstration
    bool failed = false;      // the run failed (counts for nothing)
    double time = -1;         // the judged time (s), < 0 = none
    double session_best = -1; // the session's best lap before this one (s), < 0 = none
    int result = -2;
};
bool sets_record(const RecordFinish& f);
bool locks_retry(const RecordFinish& f);

// The arcade time trial (presentation §B7) is one timed lap: its car finishes on the tick it
// completes its first lap (a flying start's first line crossing only starts it), whatever the
// event's lap count says (the challenges' 2 is never read).
constexpr int kTimeTrialLaps = 1;
// A run without a field ends at the line once it has completed its `run_laps` laps (the time
// trial: kTimeTrialLaps); a free run (no laps) never does.
constexpr bool solo_run_finished(int laps_completed, int run_laps) {
    return run_laps > 0 && laps_completed >= run_laps;
}

class TimeTrialOverlay {
public:
    // Its timing (presentation §B7): drawn from 5 s after the run ended; from then confirm
    // (Circle / Cross) ends the race at once, else 10 s later. `t` = seconds since the end.
    static constexpr double kShowDelay = 5.0, kHold = 10.0;
    static bool ends_race(double t, bool confirm) { return t > kShowDelay && (confirm || t > kShowDelay + kHold); }
    struct Data {
        int rank = -1;         // place in the records (0 = 1st), -1 = not in them
        bool speed = false;    // the top-speed machine test: "Max Speed", RECORD SPEED
        double value = -1;     // the best lap or the time to the mark (s), or the top speed (km/h)
        bool imperial = false; // the speed in mph
    };
    // The flickering label of a place: NEW RECORD for the 1st, else RECORD TIME (RECORD SPEED
    // in the top-speed test); nullptr outside the 12 places.
    static const char* record_label(int rank, bool speed);
    // t = seconds since the run ended.
    void draw(SDL_Renderer* r, text::GameFonts& fonts, double t, const Data& d, const SDL_FRect& dst);
};

// GT3's licence / time-trial result presenter. Frames
// (60 Hz) count from the frame the result is decided (f = 0); the live race keeps running
// behind it.
//   Medal: wait 6, black dim 0 -> 1/3 over 30 frames (the jingle at its end, frame 37), a
//   further 180 (gold) / 30 frames, then the model (race/gold|silver|bronze.prm, drawn by
//   the race screen between draw_dim and draw_medal with model_weight: weight over 60
//   frames, 2 s fly-in then the loop), the word (GOLD / SILVER / BRONZE, sw_20 x 1.25 at
//   (320, 336), alpha over ~31 frames, shadowed) and the time ((320, 112), over 60 frames);
//   a 300-frame hold, then 300 frames that confirm (Circle / Cross) can skip.
//   No medal (slower than bronze / FAIL): after 60 frames a wash of (160, 160, 255) subtracted
//   from the frame (blend 0x42; alpha 0 -> 0x40 of 0x80 over 30 frames: darker, the blue gone
//   first) and the text in two copies 30 px above / below y 224 that merge over
//   ~31 frames (the time at y 140 for TIME EXPIRED); a 300-frame hold, then 48 frames
//   (licence) or 240 confirm-skippable frames (time trial).
class LicenseResultOverlay {
public:
    static constexpr int kDimStart = 7, kDimFrames = 30, kJingleFrame = kDimStart + kDimFrames;
    static int model_start(int medal) { return kJingleFrame + (medal == 0 ? 180 : 30); }
    static constexpr int kTextFrames = 31, kHold = 300;
    static constexpr int kFailDelay = 60, kWashFrames = 30;
    static int fail_text_start() { return kFailDelay + kWashFrames; }
    // Frame from which confirm may end the presentation (-1: never), and the frame it ends.
    static int skippable_from(int medal, bool time_trial);
    static int end_frame(int medal, bool time_trial);
    // The medal model's composite weight (0 before it starts).
    static float model_weight(int frame, int medal);

    // Medal: the dim (drawn before the model) and the word + time (after it).
    void draw_dim(SDL_Renderer* r, int frame, const SDL_FRect& dst);
    void draw_medal(SDL_Renderer* r, text::GameFonts& fonts, int frame, int medal, double time, const SDL_FRect& dst);
    // No medal: `text` ("FAIL", "TIME EXPIRED": game text, the realtime text's own bytes); `time` < 0 = no time line.
    void draw_fail(SDL_Renderer* r, text::GameFonts& fonts, int frame, const std::string& text, double time,
                   const SDL_FRect& dst);
};

// Gran Turismo Concept's examination message: the pod race's disqualification (concept §9.2: SimpleExamDisplay with
// its SimpleExamMessages, GT3's time-trial fail display with a byte that keeps the message up). Steps count at 60 a
// second from the display's stage 1 (step 1: the fail jingle, our first step after the disqualification); the 60 Hz
// builds' values (2002 Tokyo-Geneva Europe's 50 Hz program holds the same times: 50 steps, a fade of 0.02, 150, 200).
//   SimpleExamDisplay::vf23: sub 0 sets a 60-step timer; the message starts once it has run out (step 61, its fade 0).
//   SimpleExamMessages::vf2 (one call a step, then SimpleExamMessages::vf3 counts its timer down): state 1 adds the
//   fade step to the fade (EE singles) until it is 1 or more (61 steps: the last one about 1.0167), then a 180-step
//   hold; at its end the fade is set to 1 and, with the byte (+0x1C: the two-player halves) set, the message stays,
//   flagged held (+0x1D); else state 3 takes the step off until the fade is below 0 (61 steps: the EE's subtraction
//   drops the step's low bits in the alignment), and the message is done (+1, no longer drawn).
//   SimpleExamDisplay::vf23 sub 3: then 240 steps or a confirm (pad bit 0x40) and the display's stage 3, the next
//   step event 1: the race ends. So the message is up for 302 steps (5 s) and the race ends 4 s after it has gone.
//   SimpleExamMessages::vf5 draws, while the message is up, the wash (160, 160, 255) with alpha
//   (int(fade x 128) & 0xFF) >> 1 in the GS's 0x80 units (half at most), subtracted from the screen (blend 0x42), and the text in `sw_20` at
//   1.5 x 1.5, (160, 192, 64) with alpha int(fade x 128) & 0xFF, in two copies at y 224 + s and 224 - s,
//   s = int((1 - fade) x 30) (in doubles, toward zero), centred on x 320: the copies meet as it fades in and part again
//   as it fades out. In the game's wide mode (16:9) the text's x scale is 0.75 (it keeps its 4:3 shape on the
//   stretched picture) and the wash runs from x = 320 - (320 x 4 / 3 + 1) for int(2 x (320 x 4 / 3 + 1)): -107 for
//   855, the frame widened to the 16:9 screen as the HUD's pushed rows (106 a side). Ours: `wide` (a screen wider than
//   4:3, the HUD's 16:9 rules) draws the text in the 640 x 448 frame kept 4:3 in the middle of the rectangle (as
//   race::Hud lays out its frame) and the wash over the whole rectangle.
class ConceptExamMessage {
public:
    static constexpr int kDelay = 60; // SimpleExamDisplay::vf23 sub 0 (Geneva Europe 50)
    static constexpr int kHold = 180; // SimpleExamMessages::vf2 state 1 -> 2 (Geneva Europe 150)
    static constexpr int kWait = 240; // SimpleExamDisplay::vf23 sub 3 (Geneva Europe 200)
    // The fade's step, 1/60 (Geneva Europe 0.02; the Asian Tokyo-Geneva's one bit lower, as many steps).
    static constexpr u32 kFadeStepBits = 0x3C888889;

    struct Look {
        bool shown = false; // the message is drawn (started and not done)
        bool held = false;  // a staying message's hold has ended (the two-player half is flagged)
        float fade = 0;     // the message's fade (+0x10, the same as +0x14)
    };
    // The message at display step `step` (1 = stage 1); `stay`: the two-player halves' (never fades out).
    static Look at(int step, bool stay);
    static int start_step() { return kDelay + 1; }
    static int fade_in_steps();  // 61
    static int fade_out_steps(); // 61
    // The step a staying message is flagged held (302), the step the message is done (363), the first step a confirm
    // ends the wait (364) and the step event 1 is posted without one (604).
    static int held_step() { return start_step() + fade_in_steps() + kHold; }
    static int done_step() { return held_step() + fade_out_steps(); }
    static int confirm_from() { return done_step() + 1; }
    static int event_step() { return done_step() + kWait + 1; }

    // Draws the message as `look` (nothing when it is not shown); `text` is game text, `wide` the game's wide mode.
    static void draw(SDL_Renderer* r, text::GameFonts& fonts, const Look& look, const std::string& text,
                     const SDL_FRect& dst, bool wide = false);
    // The frame the text is drawn in: `dst`, or with `wide` the 4:3 box of its height in its middle.
    static SDL_FRect text_frame(const SDL_FRect& dst, bool wide);
    // The draw's values: alpha in the GS's 0x80 units (int(fade x 128) & 0xFF; the wash half) and the copies' split.
    static int alpha128(float fade);
    static int split(float fade);
};

// What a quick-menu item does: the item's .mbl action string, as the original's quick-menu
// control turns it into its result code. Every action of the
// disc's quick-menu layouts has one (test race_quick_menu_actions_disc); None = unknown.
enum class QmAction {
    None,
    Start,       // qm_start / qm_try_again: run (again)
    FreeRun,     // qm_free_run: the course alone before a GT race
    Replay,      // qm_replay
    Demo,        // qm_demo: the computer drives the course
    SaveReplay,  // qm_save_replay
    SaveGhost,   // qm_save_ghost
    LoadGhost,   // qm_load_ghost
    Records,     // qm_records
    Logger,      // qm_logger: data logger
    Option,      // qm_option
    Setting,     // qm_setting
    NextSession, // qm_next_session: the next championship round
    SaveGame,    // qm_save_game: the save page (championships)
    Exit,        // qm_exit (also "Yes" on exit_sure)
    Yes,         // qm_yes (ghost_dlg)
    No,          // qm_no
};
QmAction quick_menu_action(std::string_view action);

// The list column a quick-menu widget shows and its row (0-based), by the widget's game-code
// class, as the list setters read list entry n - 1 (fn_0012D8C0): qm_list_car_name<n> the car
// name (0x12D040), qm_list_time<n> the time (0x12D240), qm_pt<n> the points (0x12D328); else by
// the names rank<n>_name / rank<n>_time; None for any other widget.
enum class QmColumn { None, Name, Time, Points };
QmColumn quick_menu_column(const menu::Element& e, int& row);

// The result menu's list after a race: the finishing order `finish` (fn_0012F070, only when the
// player finished). Left by pause EXIT (not finished): a championship round's list is not
// refilled (0x1338EC), the list of its pre-round menu, `grid` (the grid order, no times, the
// player's row marked), when there is one; a GT race's is cleared (0x13306C), every row "---"
// with no time and no player mark; other runs keep `finish`.
enum class ResultList { Other, GtRace, Championship };
std::vector<ResultRow> result_menu_list(ResultList kind, bool finished, std::vector<ResultRow> finish,
                                        const std::optional<std::vector<ResultRow>>& grid);

// The free practice before a GT race or a championship round (the pre-race menus' FREE RUN, action 5; gt_mode §22.5): every
// car of the field runs it, and each keeps its best lap of that practice (ms; kPracticeNoTime for none). `best` is by
// entry: 0 the player, k opponent k - 1.
constexpr u32 kPracticeNoTime = 0x157529FF; // GT3's "no time" (359,999,999 ms)
constexpr int kQuickMenuRows = 6; // the places the quick menus' layouts list
// Whether the practice re-grids the field (0x133B38, and fn_0012E920's own test): the player set a lap.
bool practice_regrids(std::span<const u32> best);
// The grid after it (GT race fn_0012E920, championship fn_0018DFA8): each pair of entries with different best laps counts
// one place against the slower (an unsigned compare, so no time is the slowest; equal times count nothing), then each
// entry in entry order takes the slot of its count, or the next one not yet taken (equal times in entry order). Entry k's
// new grid slot.
std::vector<int> practice_grid(std::span<const u32> best);
// The GT race pre-race menu's list after a free practice (fn_0012F160 with its flag 0, 0x133174; before the first, flag 1:
// every time none): the rows in grid order (`rows`, by grid slot), each with its car's best lap of the practice. A
// championship round's list (fn_0012F290, 0x133B84) is the grid with the points: its layout has no time column, and its
// entries keep no time.
void practice_list_times(std::vector<ResultRow>& rows, std::span<const u32> best);

// The race quick menus run on the same page manager as every other menu
// (menu::flow::MenuController over menu/<set>.mbl + menu/<LANG>/<set>1.pmb):
// the icons in a horizontal row in the "menu" window (4 px apart, centred when
// they fit, else scrolling with the focus, easing 30 % per frame), the focus
// pulse, the focused item's help layer, the confirm blink (page flags 0xC0),
// popups (exit_sure, ghost_dlg) and the menu sound effects ("select", "next",
// "return", ...; take_sounds()).
class QuickMenu {
public:
    QuickMenu();
    ~QuickMenu();
    // `pmb` e.g. "qm_arc_result1.pmb", "qm_arc_2p_result1.pmb", "qm_arc_tt_ltd1.pmb".
    bool load(const Vfs& vfs, SDL_Renderer* r, text::GameFonts& fonts, const std::string& pmb,
              const std::string& lang = "US");
    // The same from any reader of the menu files (tests).
    bool load(const menu::flow::FileReader& read, SDL_Renderer* r, text::GameFonts& fonts, const std::string& pmb,
              const std::string& lang = "US");
    bool loaded() const { return ctl_ != nullptr; }
    // The list (quick_menu_column): row i = list entry i, the player's row in orange.
    void set_rows(std::vector<ResultRow> rows) { rows_ = std::move(rows); }
    // Code-filled text widgets by name (e.g. qm_license_name, qm_license_time_gold).
    void set_text(const std::string& widget, std::string text) { texts_[widget] = std::move(text); }
    // Code-filled text widgets by their game-code class (e.g. qm_rank_name1, qm_rank_time1:
    // the layouts name these widgets differently); only text elements take it, and a
    // class text wins over the result rows.
    void set_class_text(const std::string& cls, std::string text) { class_texts_[cls] = std::move(text); }
    // A page of the flow file whose own layout (menu/<LANG>/<set><N>.pmb, N = the page's
    // number) is drawn over the root page: the licence tests' description panels.
    bool add_page_layout(const Vfs& vfs, SDL_Renderer* r, const std::string& mbl_page, const std::string& lang = "US");
    // Which items of the root page can be chosen (menus §11), after load(); without it every
    // item can. A disabled item stays focusable, is drawn darkened and refuses confirm.
    void set_items(const QuickMenuItems& items) { *items_ = items; }
    bool item_enabled(const std::string& item) const;

    // What the player chose: an item of the root page after its confirm feedback
    // ("start", "replay", "save_replay", "option", "exit", ...), or of a dialog page
    // ("yes1" / "no1" on "ghost_dlg", "yes1" on "exit_sure"); empty item = nothing.
    struct Choice {
        std::string item, page;
        std::string action; // the item's .mbl action (quick_menu_action())
        bool empty() const { return item.empty(); }
    };
    // Runs the menu for `dt` seconds of 60 Hz frames with the logical keys held
    // (menu::flow::MenuKeys bits). Keys already held when the menu opened count
    // only after they were released.
    Choice update(u16 held_keys, double dt);
    // One frame (tests, scripted choices).
    Choice tick(u16 held_keys);
    std::vector<std::string> take_sounds();

    void draw(SDL_Renderer* r, const SDL_FRect& dst);
    // Pointers (menu units, 640x448 y up; MenuController::tap / hover): a tap on the focused
    // item confirms it (its choice comes from update()), on another focuses it; a hover
    // focuses the item under it. False when nothing was hit.
    bool tap(float x, float y);
    bool hover(float x, float y);
    const std::string& focused() const;
    bool focus(const std::string& item); // false if the page has no such item
    // Opens a dialog page of the same layout ("exit_sure", "ghost_dlg") as a popup over
    // the root page, or "root" (closes any popup). False if there is no such page.
    bool open_page(const std::string& name);
    bool on_root() const;
    const std::string& page() const;
    bool busy() const; // a confirm feedback / page change is running
    // The flow file's link of an item on the current page ("exit" -> "exit_sure"), or "".
    std::string link(const std::string& item) const;
    // The flow file's action of an item on the current page ("start" -> "qm_start"), or "".
    std::string action(const std::string& item) const;

private:
    void reopen_root(const std::string& focus_item);
    Choice exit_choice(const std::string& page_name) const;
    const menu::MblItem* current_item(const std::string& item) const; // on the current page, or null

    std::unique_ptr<menu::flow::MenuSet> set_;
    std::unique_ptr<menu::flow::MenuController> ctl_;
    std::unique_ptr<menu::MenuRenderer> renderer_;
    std::vector<ResultRow> rows_;
    std::map<std::string, std::string> texts_;
    std::map<std::string, std::string> class_texts_;
    std::optional<menu::MenuScene> inset_;
    std::unique_ptr<menu::MenuRenderer> inset_renderer_;
    u32 inset_age_ = 0;                  // frames since the inset page was added
    text::GameFonts* fonts_ = nullptr;   // the fonts the menu was loaded with (the inset's text)
    u16 ignore_ = 0xFFFF; // keys held since the menu opened
    double acc_ = 0;
    std::vector<std::string> sounds_;
    std::shared_ptr<std::optional<QuickMenuItems>> items_ = std::make_shared<std::optional<QuickMenuItems>>();
};

// The result a race reports to the menus (GT mode records place, prize, trophy mark, best
// time from it). The original records it when the live race ends, before the replay
// (the place and prize are taken right after the race, then the replay runs; menus §11), so
// we latch it there: replays re-run the field and must not change it, and every way out
// (quick-menu EXIT, replay pause EXIT, leaving from a replay) reports the latched run. A new
// live run (Retry) drops it.
class RaceResultLatch {
public:
    // The live run ended: keep its result (the first capture wins).
    void capture(menu::flow::GameResult r) {
        if (!latched_) latched_ = std::move(r);
    }
    void reset() { latched_.reset(); }
    bool has() const { return latched_.has_value(); }
    // What to post when leaving: the latched run if any, else `current` (an unfinished live
    // run). Flags decided after the run (retiring from a championship, the prize page /
    // records already shown, the car's dirt and engine condition) come from `current`.
    menu::flow::GameResult for_leave(menu::flow::GameResult current) const {
        if (!latched_) return current;
        menu::flow::GameResult r = *latched_;
        r.abandoned = current.abandoned;
        r.records_done = current.records_done;
        r.prize_shown = current.prize_shown;
        if (current.car_dirt >= 0) r.car_dirt = current.car_dirt;
        r.car_condition = current.car_condition;
        r.car_odometer = current.car_odometer, r.odometer_added = current.odometer_added;
        r.car_wear_m = current.car_wear_m, r.car_oil_m = current.car_oil_m;
        r.garage_car = current.garage_car;
        return r;
    }

private:
    std::optional<menu::flow::GameResult> latched_;
};

} // namespace gt3r::race
