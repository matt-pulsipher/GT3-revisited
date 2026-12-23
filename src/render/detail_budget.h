#pragma once

// Automatic car detail (ours; a setting of each game): the cars start at the game's own levels of detail and their showroom
// rims at the fewest copies; triangles are added while the frames keep up and taken away when they do not. This is how many;
// render/detail_plan.h shares them out. docs/dev/RENDERING.md "Automatic car detail".

#include <cstddef>
#include <optional>
#include <string_view>

namespace gt3r::render {

// The cars' detail in races, a setting of each game ([video] car_detail): the game's own levels of detail by size on screen,
// more than that while the frame rate holds (DetailBudget, DetailPlan), or every car's nearest model at any size.
enum class CarDetail { Original, High, Full };
// Its config.ini words: original, high, full.
const char* car_detail_word(CarDetail d);
std::optional<CarDetail> parse_car_detail(std::string_view word); // (any case, spaces round it)
// The default: High on phones and tablets, Full elsewhere.
CarDetail default_car_detail(bool mobile);

// How much the race view's picture may have, found by trying: fed every frame, decides once a second. It counts triangles, and
// the pixels the turning rims' copies paint as triangles (kRimPixels): a rim that fills the picture costs by its size. Frames
// that suddenly miss do not wait for the second: the added detail is halved at once, and comes back by steps. The target
// and what counts as a missed frame are the dynamic resolution's (render/dynamic_scale.h): 60 frames a
// second, or the display's whole number of refreshes next to it; a late frame only when the next one does not make up for it.
class DetailBudget {
public:
    // What the frame means for the dynamic resolution, which sees the same frames.
    enum class State {
        Idle,    // nothing to take away: the resolution judges the frame
        Growing, // trying more triangles, or just took some away: the resolution waits
        Cushion, // there is detail to take away first: the resolution sees no slow frames, and may go up
    };

    static constexpr float kRimPixels = 32; // a rim copy's pixels that count as a triangle (a guess at a phone's GPU)

    void reset(float refresh_hz); // (0: unknown)
    // Keep the budget across a change of mode. Judge slow frames against the cap too, when it is lower.
    void set_refresh(float refresh_hz, float cap_fps = 0);
    // The picture about to be drawn: the triangles there are for more than the game's own detail, `last_total` the last
    // picture's triangles with its rims' pixels.
    size_t room(size_t last_total);
    // What of it was used, and whether more detail was wanted than there was room for.
    void planned(size_t extra, bool wants_more);
    // One frame's wall time.
    State frame(double frame_ms);
    // The frame time for the dynamic resolution to judge after frame(), one of the two at a time: none (below 0) while the
    // detail changes, never a slow one while there is detail to take away.
    double for_resolution(double frame_ms) const;
    // The resolution has just gone up: the next 2.2 s of frames are its to judge.
    void resolution_went_up() { resolution_ms_ = 2200; }

    double target_ms() const { return target_ms_; }
    size_t budget() const { return budget_; }
    size_t extra() const { return extra_; }

private:
    void start_window();
    void cut_at_once();
    void ease(double frame_ms);
    double target_ms_ = 1000.0 / 60.0, refresh_ms_ = 1000.0 / 60.0;
    size_t budget_ = 0, extra_ = 0, total_ = 0; // (0: the game's own detail)
    bool fed_ = false, wants_more_ = false;     // the picture since the last frame; its planned()
    double late_ms_ = 0;                        // the last frame, when late: judged with the next
    // This window's.
    double window_ms_ = 0, totals_ = 0;
    int frames_ = 0, missed_ = 0, wanting_ = 0;
    int settle_ = 0;                            // windows not judged after a load, a pause or a step down
    bool cut_ = false;                          // `settle_` is a step down's
    double resolution_ms_ = 0;                  // resolution_went_up(): what is left of it
    bool probed_ = false;                       // the last change was a step up
    size_t before_probe_ = 0;
    size_t ceiling_ = 0;                        // a budget that was too much (0: none): not tried again until...
    static constexpr int kShortestHold = 15;
    int ceiling_windows_ = 0, hold_ = kShortestHold; // ...this many windows have passed (twice as many after each)
    int clean_ = 0;                             // windows without a miss since then: a minute of them, and the short hold again
    int slow_ = 0;                              // judged windows too slow in a row, the added detail cut in each
    bool quick_ = true;                         // no step down yet: larger steps up
    State state_ = State::Idle;
    // The cut within a second: the most added detail for now.
    static constexpr size_t kNoCap = size_t(-1);
    size_t cap_ = kNoCap, uncapped_ = 0;          // (the room without it)
    double since_miss_ms_ = 1e9, since_cut_ms_ = 1e9;
    double cap_wait_ms_ = 0, cap_hold_ms_ = 1000; // until it next goes up; the wait after a cut
    int sudden_ = 0;                              // cuts of this kind, none of them 10 s apart
};

} // namespace gt3r::render
