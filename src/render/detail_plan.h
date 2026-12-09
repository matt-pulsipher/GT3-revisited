#pragma once

// Automatic car detail: the room DetailBudget finds in a picture, shared out among its cars. A game fills in its cars
// (begin, car, share_models), makes their draw items with the model each got (nearest, add_items) and lets finish() give the
// turning showroom rims their copies. docs/dev/RENDERING.md "Automatic car detail".

#include "render/detail_budget.h"
#include "render/view3d.h"

#include <array>
#include <cstddef>
#include <vector>

namespace gt3r::render {

struct DetailCar {
    float size = 0;          // on screen, in any unit
    bool own = false;        // the view's own car: it counts as twice as large, and its rims may have twice the copies
    size_t model_cost = 0;   // the nearest model's triangles over the game's level's; 0: it is at that level already
    bool model_held = false; // it had the nearest model in the last picture
    bool model = false;      // (out) it gets it
    // Its turning rims' fewest copies: a copy a sample, and at least kFewestNear on a car the game draws at level 0 (fewer
    // show there as separate rims).
    static constexpr int kFewestNear = 4;
    int fewest = 1;
    static constexpr int kMostCopies = 32; // at any size and gap (another car than the view's own: half)
    int most_copies() const { return own ? kMostCopies : kMostCopies / 2; }
    // The triangles of its rims' copies over the fewest, at each of kRimGaps; all 0: no rims turning.
    static constexpr std::array<float, 4> kRimGaps{12.0f, 6.0f, 3.0f, 1.5f};
    std::array<size_t, 4> rim_cost{};
    int rim_held = -1;       // the last picture's `rim`
    int rim = -1;            // (out) an index of kRimGaps; -1: the fewest copies
};
// The room shared out: first every car's nearest model, the largest on screen first, then its rims' copies, the view's own
// car a step of kRimGaps ahead of the others, who do not get the last.
// Each returns whether it ran out of room, and takes what it used from `room`. `margin`: the triangles that must be left
// over for a car to go up, not for it to stay, so that a car at the limit does not change to and fro.
bool share_models(std::vector<DetailCar>& cars, size_t& room, size_t margin);
bool share_rims(std::vector<DetailCar>& cars, size_t& room, size_t margin);

// The view the cars are drawn in.
struct DetailView {
    Vec3 eye, right, up, forward;
    float tan_x = 1, tan_y = 1;    // half its picture's width and height at depth 1
    float width = 0, height = 0;   // pixels
    int samples = 1;               // the renderer's a pixel (1: no sample masks)
    bool rim_copies = false;       // GpuContext::spin_copies

    DetailView() = default;
    DetailView(const GpuContext& ctx, const View3D& target, const Vec3& eye_at, const Mat4& view, const Mat4& proj);
    bool sees(const Vec3& at, float radius) const;
    int far_copies() const { return rim_copies ? samples : 1; }
};

class DetailPlan {
public:
    // A picture of `cars` cars (an index stays the same car's), its target's last one `last_triangles` large.
    void begin(DetailBudget& budget, const DetailView& view, size_t last_triangles, size_t cars);
    // A view without it: nothing is held for the next picture.
    void stop();
    bool active() const { return budget_ != nullptr; }
    const DetailView& view() const { return view_; }
    // Car i in view: its size, whether it is the view's own car (the one the camera follows), whether the game draws it at level 0, and the triangles of its nearest model and of the game's
    // level (0 and 0 when they are the same one). Cars not told of stay as the game has them.
    void car(size_t i, float size, bool own, bool near_level, size_t nearest_triangles, size_t level_triangles);
    void share_models();
    bool nearest(size_t i) const { return active() && i < cars_.size() && cars_[i].model; }
    // Car i's draw items are [first, end) of the list finish() gets.
    void add_items(size_t i, size_t first, size_t end);
    // The copies of the cars' turning rims (DrawItem::spin_turn), as the renderer counts them (spin_copy_count). A copy costs
    // its triangles and the pixels it paints: a rim close to the camera has no more triangles but many times the pixels, and
    // every copy paints them.
    void finish(std::vector<DrawItem>& items);

private:
    struct Range {
        size_t first = 0, end = 0;
    };
    DetailBudget* budget_ = nullptr; // between begin() and finish() or stop()
    DetailView view_;
    std::vector<DetailCar> cars_;
    std::vector<Range> ranges_;
    size_t room_ = 0, room_at_first_ = 0, margin_ = 0;
    bool wants_more_ = false;
    size_t rim_fill_ = 0; // the pixels the last picture's copies painted, as triangles (DetailBudget::kRimPixels)
};

} // namespace gt3r::render
