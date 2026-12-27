// The 3D pipelines built ahead (render/warm_keys.h).
#include "render/warm_keys.h"
#include "test_framework.h"

#include <set>

using namespace gt3r;
using namespace gt3r::render;

namespace {

WarmDevice device(bool multisampled, bool stencil = true) {
    return {.multisampled = multisampled, .stencil = stencil, .spin_copies = true, .half_samples = multisampled};
}

std::set<u64> packed(const std::vector<PipelineKey>& keys) {
    std::set<u64> s;
    for (const PipelineKey& k : keys) s.insert(k.pack());
    return s;
}

PipelineKey plain(BlendMode blend, CullMode cull, bool depth_write, AlphaWrite alpha) {
    PipelineKey k;
    k.blend = blend, k.cull = cull, k.depth_write = depth_write, k.alpha = alpha, k.plain = true;
    return k;
}

} // namespace

TEST(warm_keys_are_canonical_and_unique) {
    for (bool multisampled : {false, true})
        for (bool stencil : {false, true}) {
            const WarmDevice d = device(multisampled, stencil);
            const std::vector<PipelineKey> keys = warm_keys(d);
            CHECK(packed(keys).size() == keys.size());
            for (const PipelineKey& k : keys) {
                CHECK(canonical_key(k, d) == k);
                CHECK(stencil || (!k.stencil && !k.cover));
                CHECK(multisampled || (!k.alpha_coverage && !k.half_samples && k.offscreen != 5));
            }
        }
}

TEST(warm_keys_hold_every_way_a_course_face_draws) {
    for (bool multisampled : {false, true}) {
        const std::set<u64> keys = packed(warm_keys(device(multisampled)));
        for (CullMode c : {CullMode::Back, CullMode::None, CullMode::Front})
            for (const PipelineKey& pass : {plain(BlendMode::Opaque, c, true, AlphaWrite::Keep), plain(BlendMode::Opaque, c, true, AlphaWrite::Write),
                                            plain(BlendMode::Alpha, c, true, AlphaWrite::Keep), plain(BlendMode::Alpha, c, true, AlphaWrite::Write),
                                            plain(BlendMode::Alpha, c, false, AlphaWrite::Keep), plain(BlendMode::Alpha, c, false, AlphaWrite::Write)})
                for (int path = 0; path < 3; ++path)
                    for (bool depth_bias : {false, true}) {
                        PipelineKey k = pass;
                        k.fast_plain = path >= 1, k.fast_uvr = path == 2, k.depth_bias = depth_bias;
                        CHECK(keys.count(k.pack()) == 1);
                        k.no_discard = true;
                        CHECK(keys.count(k.pack()) == 1);
                        k.no_discard = false, k.clipped = true;
                        CHECK(keys.count(k.pack()) == 1);
                        if (!multisampled || k.blend != BlendMode::Opaque) continue;
                        k.alpha_coverage = true;
                        CHECK(keys.count(k.pack()) == 1);
                        k.clipped = false;
                        CHECK(keys.count(k.pack()) == 1);
                    }
    }
}

// Passes found built mid-race once: the modelled rims of a car on the frame alpha, a glass on them, and a course's overlay
// without depth writes.
TEST(warm_keys_hold_the_cars_rims_and_the_overlays) {
    const std::set<u64> keys = packed(warm_keys(device(false)));
    PipelineKey rim;
    rim.cull = CullMode::None, rim.alpha = AlphaWrite::Write, rim.spin_copy = true, rim.stencil = 2;
    CHECK(keys.count(rim.pack()) == 1);
    rim.blend = BlendMode::DestAlphaAdd, rim.depth_write = false;
    CHECK(keys.count(rim.pack()) == 1);
    rim = PipelineKey{};
    rim.blend = BlendMode::Alpha, rim.cull = CullMode::None, rim.depth_write = false, rim.spin_copy = true;
    CHECK(keys.count(rim.pack()) == 1);
    PipelineKey overlay = plain(BlendMode::DestAlphaAdd, CullMode::None, false, AlphaWrite::Keep);
    overlay.depth_bias = overlay.no_discard = true;
    CHECK(keys.count(overlay.pack()) == 1);
    overlay = plain(BlendMode::Opaque, CullMode::Front, false, AlphaWrite::Keep);
    overlay.depth_bias = overlay.fast_plain = true;
    CHECK(keys.count(overlay.pack()) == 1);
}

// Passes Gran Turismo 4's races built late (PipelineKey::pack(), a sweep of 16 courses and a race of 32 cars): the blurred face
// of a turning wheel and its full alpha, what is blended over a car without its depth, and the cars of the gap pop-ups.
TEST(warm_keys_hold_gran_turismo_4s_cars) {
    for (bool multisampled : {false, true}) {
        const std::set<u64> keys = packed(warm_keys(device(multisampled)));
        for (u64 k : {0x4008229ull, 0x8088008ull, 0x9004020209ull, 0x19004020209ull, 0x19004020211ull, 0x9040020000ull, 0x9040020008ull})
            CHECK(keys.count(k) == 1);
        // The same glint in a gap picture and on the track (Tsukuba, 32 cars): only the latter writes frame alpha.
        for (AlphaWrite alpha : {AlphaWrite::Keep, AlphaWrite::Write}) {
            PipelineKey glint = plain(BlendMode::DestAlphaAdd, CullMode::Back, false, alpha);
            glint.stencil = 1, glint.no_discard = true;
            CHECK(keys.count(glint.pack()) == 1);
        }
    }
}

// A GT Mode screen's car (a transmission picture on the frame alpha): its glass's coverage laid again, its reflections,
// its glass's first pass and the alpha 0 where the cover bit is set.
TEST(warm_keys_hold_a_transmission_pictures_car) {
    const std::set<u64> keys = packed(warm_keys(device(false)));
    PipelineKey lay = plain(BlendMode::Alpha, CullMode::Back, false, AlphaWrite::Keep);
    lay.coverage = lay.transmission = true, lay.stencil = 5, lay.cover_alpha = 2;
    CHECK(keys.count(lay.pack()) == 1);
    PipelineKey refl;
    refl.blend = BlendMode::DestAlphaAdd, refl.cull = CullMode::Back, refl.depth_write = false;
    refl.coverage = refl.transmission = refl.env_refl = true, refl.stencil = 3;
    CHECK(keys.count(refl.pack()) == 1);
    PipelineKey glass = plain(BlendMode::Alpha, CullMode::Back, false, AlphaWrite::Write);
    glass.coverage = glass.fast_plain = glass.no_discard = true, glass.stencil = 1;
    CHECK(keys.count(glass.pack()) == 1);
    PipelineKey zero;
    zero.cull = CullMode::None, zero.depth_write = false, zero.alpha = AlphaWrite::Only, zero.alpha_zero = true, zero.stencil = 4;
    CHECK(keys.count(zero.pack()) == 1);
}

TEST(warm_keys_canonical_key_drops_what_makes_no_difference) {
    PipelineKey k = plain(BlendMode::Alpha, CullMode::Back, true, AlphaWrite::Write);
    k.offscreen = 5, k.alpha_coverage = true, k.stencil = 1, k.cover = true;
    const PipelineKey one = canonical_key(k, device(false, false));
    CHECK(one.offscreen == 0 && !one.alpha_coverage && !one.stencil && !one.cover && one.blend == BlendMode::Alpha);
    const PipelineKey many = canonical_key(k, device(true));
    CHECK(many.offscreen == 5 && !many.alpha_coverage && many.stencil == 1 && many.cover);
    k = plain(BlendMode::Alpha, CullMode::Back, true, AlphaWrite::Write);
    k.depth_only = true;
    CHECK(canonical_key(k, device(true)).blend == BlendMode::Opaque && canonical_key(k, device(true)).alpha == AlphaWrite::Keep);
}

// Shaders and pipelines are made at once on a Mac's Metal alone, on half the cores.
TEST(warm_up_threads) {
    for (const char* driver : {"vulkan", "direct3d12", "gles", ""}) CHECK(gpu_build_threads(driver, false, 32) == 1);
    CHECK(gpu_build_threads("metal", false, 0) == 1);
    CHECK(gpu_build_threads("metal", false, 2) == 1);
    CHECK(gpu_build_threads("metal", false, 8) == 4);
    CHECK(gpu_build_threads("metal", false, 32) == 6);
    CHECK(gpu_build_threads("metal", true, 6) == 1); // (an iPhone, an iPad)
}
