// [video] reflections = high (App::sharp_reflections): the wet road's buffer at the view's resolution
// (race::wet_road_size) and the cars' reflection cube's blur (render::env_cube_blur_passes).

#include "test_framework.h"

#include "race/wet_road.h"
#include "render/view3d.h"

using namespace gt3r;

TEST(reflection_quality_wet_road_size) {
    // No view: the original's size and passes.
    race::WetRoadSize r = race::wet_road_size({64, 128}, 2, {}, {});
    CHECK((r.size == std::array<int, 2>{64, 128}));
    CHECK((r.passes == std::array<int, 2>{2, 2}));
    // At the original's 640 x 448 (or smaller): the same.
    r = race::wet_road_size({64, 128}, 2, {640, 448}, {640, 448});
    CHECK((r.size == std::array<int, 2>{64, 128}));
    r = race::wet_road_size({64, 128}, 2, {320, 224}, {640, 448});
    CHECK((r.size == std::array<int, 2>{64, 128}));
    // Three times as fine: three times the texels, nine times the passes (2 x 9 = 18).
    r = race::wet_road_size({64, 128}, 2, {1920, 1344}, {640, 448});
    CHECK((r.size == std::array<int, 2>{192, 384}));
    CHECK((r.passes == std::array<int, 2>{18, 18}));
    // More than kMaxPasses: the scale held to sqrt(24 / n) (n = 8: sqrt 3, 1.73).
    r = race::wet_road_size({64, 64}, 8, {3840, 2160}, {640, 448});
    CHECK(r.size[0] == 111 && r.size[1] == 111);
    CHECK(r.passes[0] <= race::WetRoadSize::kMaxPasses && r.passes[0] >= 23);
    // No blur: only the size.
    r = race::wet_road_size({64, 64}, 0, {1920, 1080}, {640, 448});
    CHECK((r.size == std::array<int, 2>{192, 154}));
    CHECK((r.passes == std::array<int, 2>{0, 0}));
}

TEST(reflection_quality_cube_blur) {
    // At or below the original's size: none.
    CHECK(render::env_cube_blur_passes(128, 128, 1.0f) == 0);
    CHECK(render::env_cube_blur_passes(64, 128, 1.0f) == 0);
    CHECK(render::env_cube_blur_passes(512, 128, 0.0f) == 0);
    // Four times as fine: (4^2 / 6) / 0.25 = 10.7 passes for all of the softness, 5.3 for half.
    CHECK(render::env_cube_blur_passes(512, 128, 1.0f) == 11);
    CHECK(render::env_cube_blur_passes(512, 128, 0.5f) == 5);
    CHECK(render::env_cube_blur_passes(320, 128, 0.5f) == 2);
    CHECK(render::env_cube_blur_passes(4096, 128, 1.0f) == render::kMaxEnvCubeBlur);
}
