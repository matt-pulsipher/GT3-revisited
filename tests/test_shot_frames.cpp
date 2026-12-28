#include "test_framework.h"

#include "app/shot_frames.h"

using namespace gt3r;

TEST(shot_frames_select_in_order) {
    CHECK(parse_shot_frames("1,60,1920") == std::vector<int>({1, 60, 1920}));
    CHECK(parse_shot_frames("7") == std::vector<int>({7}));
    for (const char* bad : {"", "0", "-1", "1,1", "3,2", ",1", "1,", "1,,3", "1,2x", "1, 2", "9999999999999"})
        CHECK(parse_shot_frames(bad).empty());
}

TEST(shot_frames_number_the_filename) {
    CHECK(shot_frame_path("menu.png", 30) == "menu-30.png");
    CHECK(shot_frame_path("a.b/run.x.png", 90) == "a.b/run.x-90.png");
    CHECK(shot_frame_path("a.b/run", 7) == "a.b/run-7");
    CHECK(shot_frame_path("a.b\\run", 1) == "a.b\\run-1");
}
