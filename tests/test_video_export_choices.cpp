// The video export's saved size and shutter angle (app/video_export_choices.h): an offered value
// stays, one offered before reads as its replacement.

#include "test_framework.h"

#include "app/video_export_choices.h"

using namespace gt3r::video_export;

TEST(video_export_saved_shutter) {
    for (int c : kShutterChoices) CHECK(saved_shutter(c) == c);
    CHECK(saved_shutter(0) == 0);     // no motion blur stays no motion blur
    CHECK(saved_shutter(135) == 90);  // (offered before: 90 and 180 tie, the smaller)
    CHECK(saved_shutter(-20) == 0);
    CHECK(saved_shutter(1000) == 360);
}

TEST(video_export_saved_height) {
    for (int h : kHeights) CHECK(saved_height(h) == h);
    CHECK(saved_height(360) == 480); // (offered before 480p)
    CHECK(saved_height(448) == 1080);
    CHECK(saved_height(0) == 1080);
}
