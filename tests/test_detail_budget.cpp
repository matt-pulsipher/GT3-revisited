// Automatic car detail (render/detail_budget.h, render/detail_plan.h): the budget found by trying, and how it is shared out.

#include "test_framework.h"

#include "render/detail_plan.h"

#include <algorithm>
#include <cmath>

using namespace gt3r::render;

namespace {
// A 60 Hz display with vsync and a GPU that draws `fast` triangles in a 60th of a second.
struct Phone {
    DetailBudget budget;
    size_t last = 0;
    int slow_frames = 0;
    // `seconds` of a race: `fixed` triangles whatever the detail, up to `most` more wanted in pieces of `piece`.
    void run(double seconds, size_t fixed, size_t most, size_t fast, size_t piece = 4000) {
        slow_frames = 0;
        for (double t = 0; t < seconds * 1000;) {
            const size_t room = budget.room(last);
            const size_t extra = std::min(room, most) / piece * piece;
            budget.planned(extra, extra < most / piece * piece);
            last = fixed + extra;
            const double ms = std::ceil(double(last) / double(fast) - 1e-9) * 1000.0 / 60.0;
            budget.frame(ms);
            slow_frames += ms > 20;
            t += ms;
        }
    }
};
} // namespace

TEST(detail_budget_grows_to_what_is_wanted) {
    Phone p;
    p.budget.reset(60);
    CHECK(p.budget.room(50000) == 0); // the game's own detail at first
    p.run(40, 50000, 200000, 1000000);
    CHECK(p.budget.extra() == 200000);
    CHECK(p.slow_frames == 0);
    const size_t settled = p.budget.budget();
    p.run(60, 50000, 200000, 1000000); // nothing more wanted: no more taken
    CHECK(p.budget.budget() == settled);
}

TEST(detail_budget_stays_under_the_limit) {
    Phone p;
    p.budget.reset(60);
    p.run(60, 50000, 400000, 200000);
    p.run(300, 50000, 400000, 200000);
    CHECK(p.last <= 200000);
    CHECK(p.last >= 150000);
    CHECK(p.slow_frames < 300); // under 2 in a hundred, all from trying more
    // A heavier course leaves the cars less, and one over the limit by itself the game's own detail.
    p.run(60, 150000, 400000, 200000);
    CHECK(p.last <= 200000);
    p.run(30, 250000, 400000, 200000);
    CHECK(p.budget.extra() == 0);
    CHECK(p.budget.frame(33.3) == DetailBudget::State::Idle); // (not fed: the resolution's turn)
}

TEST(detail_budget_tries_again_soon_in_the_next_race) {
    Phone p;
    p.budget.reset(60);
    p.run(400, 50000, 400000, 200000); // (the long hold)
    p.budget.frame(16.7);       // a frame without a race picture
    p.run(40, 50000, 400000, 1000000); // more room now
    CHECK(p.last > 250000);
    CHECK(p.slow_frames == 0);
}

// Something suddenly large (a wheel close to a replay's camera): the added detail is halved after two misses, not after a
// second, and comes back once it is gone.
TEST(detail_budget_cuts_at_once) {
    DetailBudget b;
    b.reset(60);
    size_t last = 50000;
    const auto picture = [&](double ms) {
        const size_t extra = std::min<size_t>(b.room(last), 100000);
        b.planned(extra, extra < 100000);
        last = 50000 + extra;
        return b.frame(ms);
    };
    for (int i = 0; i < 60 * 40; ++i) picture(1000.0 / 60);
    CHECK(b.extra() == 100000);
    const size_t budget = b.budget();
    int frames = 0;
    while (b.room(last) >= 100000 && frames < 60) picture(1000.0 / 30), ++frames;
    CHECK(frames <= 4);
    CHECK(b.room(last) <= 50000);
    CHECK(b.budget() == budget); // (the limit itself stays)
    CHECK(b.for_resolution(33.3) < 0);
    for (int i = 0; i < 60 * 5; ++i) picture(1000.0 / 60);
    CHECK(b.extra() == 100000);
}

TEST(detail_budget_leaves_frames_to_the_resolution) {
    DetailBudget b;
    b.reset(60);
    b.frame(40); // no race picture: as it is
    CHECK(b.for_resolution(40) == 40);
    b.room(50000), b.planned(20000, false);
    b.resolution_went_up();
    CHECK(b.frame(40) == DetailBudget::State::Idle);
    CHECK(b.for_resolution(40) == 40);
}

TEST(detail_budget_shares_by_size) {
    std::vector<DetailCar> cars(3);
    cars[0].size = 50, cars[1].size = 150, cars[2].size = 100;
    for (DetailCar& c : cars) c.model_cost = 5000;
    size_t room = 11000;
    CHECK(share_models(cars, room, 500));
    CHECK(!cars[0].model && cars[1].model && cars[2].model);
    CHECK(room == 1000);
    // A car goes up with the margin to spare, and stays up without it.
    room = 15000;
    CHECK(share_models(cars, room, 500));
    CHECK(!cars[0].model);
    cars[0].model_held = true, cars[1].model_held = true, cars[2].model_held = true;
    room = 15000;
    CHECK(!share_models(cars, room, 500));
    CHECK(cars[0].model && room == 0);
}

TEST(detail_budget_shares_rims) {
    std::vector<DetailCar> cars(2);
    for (DetailCar& c : cars) c.rim_cost = {2000, 6000, 14000, 30000};
    // The view's own car gets all its copies, the other at most half.
    cars[0].size = 1.5f, cars[1].size = 1, cars[1].own = true;
    CHECK(cars[1].most_copies() == 32 && cars[0].most_copies() == 16);
    size_t room = 60000;
    CHECK(!share_rims(cars, room, 0));
    CHECK(cars[1].rim == 3 && cars[0].rim == 2 && room == 16000);
    // Half of them for both before all of them for the own car.
    room = 25000;
    CHECK(share_rims(cars, room, 0));
    CHECK(cars[1].rim == 2 && cars[0].rim == 1 && room == 5000);
    // It goes first up to twice its size, then the larger one does.
    room = 14000;
    CHECK(share_rims(cars, room, 0));
    CHECK(cars[1].rim == 2 && cars[0].rim == -1 && room == 0);
    cars[0].size = 2.5f;
    room = 7000;
    CHECK(share_rims(cars, room, 0));
    CHECK(cars[0].rim == 1 && cars[1].rim == -1 && room == 1000);
    room = 0;
    CHECK(share_rims(cars, room, 0));
    CHECK(cars[0].rim == -1 && cars[1].rim == -1);
}

// [video] car_detail's words, and its default.
TEST(detail_budget_car_detail_setting) {
    for (CarDetail d : {CarDetail::Original, CarDetail::High, CarDetail::Full})
        CHECK(parse_car_detail(car_detail_word(d)) == d);
    CHECK(parse_car_detail(" FULL ") == CarDetail::Full);
    CHECK(!parse_car_detail("on") && !parse_car_detail(""));
    CHECK(default_car_detail(true) == CarDetail::Original && default_car_detail(false) == CarDetail::Full);
}
