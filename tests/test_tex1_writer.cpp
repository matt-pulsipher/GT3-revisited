// Writing Tex1 texture sets: a set taken apart (tex1::source_of) and written again, at its own GS layout or laid out
// afresh, decodes to the same textures and plays the same CLUT animations. Every set of every course on the disc.

#include "test_framework.h"
#include "model_diff.h"

#include "formats/clut_animation.h"
#include "formats/course/course_file.h"
#include "formats/model/gtm1.h"
#include "formats/tex1_writer.h"

#include <cstdio>

using namespace gt3r;

namespace {

// What differs between the textures and CLUT animations of sets `a` and `b` (empty: nothing).
std::string set_diff(ByteSpan a, ByteSpan b) {
    std::vector<scene::Texture> x, y;
    ClutTextures cx, cy;
    gtm1::decode_texture_set(a, x, "s", 0, &cx, false);
    gtm1::decode_texture_set(b, y, "s", 0, &cy, false);
    scene::Model mx, my;
    mx.textures = std::move(x), my.textures = std::move(y);
    if (std::string d = test::model_diff(mx, my); !d.empty()) return d;
    if (cx.records() != cy.records()) return "animated records";
    for (float dt : {0.0f, 0.13f, 1.7f, 9.0f}) {
        cx.player().update(dt), cy.player().update(dt);
        cx.refresh(), cy.refresh();
        for (u32 r : cx.records())
            if (!cx.rgba(r) || !cy.rgba(r) || *cx.rgba(r) != *cy.rgba(r)) return "animation colours, record " + std::to_string(r);
    }
    return {};
}

} // namespace

// A 4-bit texture with an animated palette and an 8-bit one, laid out afresh.
TEST(tex1_write_synthetic) {
    tex1::Source s;
    tex1::Palette p4;
    for (u32 i = 0; i < 16; ++i) p4.colors[i] = 0x80000000u | i * 0x10;
    s.palettes = {p4};
    for (u32 k = 0; k < 16; ++k) {
        tex1::Palette p8;
        for (u32 i = 0; i < 16; ++i) p8.colors[i] = 0x80000000u | (16 * k + i) << 8;
        s.palettes.push_back(p8);
    }
    tex1::Texture a;
    a.psm = u32(Psm::T4), a.width = 32, a.height = 16, a.palettes = {0}, a.cpsm = u32(Psm::CT32), a.tex0 = 1ull << 34;
    for (u32 i = 0; i < 32 * 16; ++i) a.texels.push_back(i % 16);
    tex1::Texture b;
    b.psm = u32(Psm::T8), b.width = 64, b.height = 64, b.cpsm = u32(Psm::CT32), b.tex0 = 1ull << 34;
    for (u32 k = 1; k <= 16; ++k) b.palettes.push_back(k);
    for (u32 i = 0; i < 64 * 64; ++i) b.texels.push_back(i % 251);
    s.textures = {a, b};
    tex1::Animation an;
    an.palette = 0, an.entries = {3, 4, 5};
    an.seconds = {0.5f, 0.25f};
    an.colours = {{0x80FF0000u, 0x8000FF00u, 0x800000FFu}, {0x80000000u, 0x80000000u, 0x80000000u}};
    tex1::Animation an8 = an;
    an8.palette = 5, an8.entries = {14, 15};
    an8.colours = {{0x80FF0000u, 0x8000FF00u}, {0x80000000u, 0x80000000u}};
    s.animations = {an, an8};
    const Bytes w = tex1::write_tex1(s);
    tex1::Source back = tex1::source_of(w);
    for (tex1::Texture& t : back.textures) t.place.reset();
    CHECK(back == s);
}

// Every texture set of every course on the disc: written at its own layout, the same parts; laid out afresh, the same
// textures and animations. Prints the GS blocks the fresh layouts take against the disc's.
TEST(tex1_write_round_trip_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t sets = 0, failed = 0;
    u64 blocks = 0, blocks_afresh = 0;
    u32 worst = 0;
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        course::CourseFile file;
        try {
            file = course::CourseFile::parse(data);
        } catch (const std::exception&) {
            continue;
        }
        for (int slot = 0; slot < course::kSlotCount; ++slot) {
            const ByteSpan s = file.section(data, slot);
            if (s.empty() || !gtm1::Gtm1::is_gtm1(s)) continue;
            const gtm1::Gtm1 g = gtm1::Gtm1::parse(s);
            for (u32 off : g.texsets) {
                const ByteSpan set = s.subspan(off);
                if (!Tex1::is_tex1(set)) continue;
                const ByteSpan own = set.first(rd32(set, 0xC));
                ++sets;
                std::string d;
                try {
                    const tex1::Source src = tex1::source_of(own);
                    const Bytes w = tex1::write_tex1(src);
                    if (!(tex1::source_of(w) == src)) d = "parts";
                    if (d.empty()) d = set_diff(own, w);
                    tex1::Source fresh = src;
                    for (tex1::Texture& t : fresh.textures) t.place.reset();
                    const Bytes f = tex1::write_tex1(fresh);
                    if (d.empty()) d = set_diff(own, f);
                    blocks += tex1::set_blocks(own), blocks_afresh += tex1::set_blocks(f);
                    if (tex1::set_blocks(f) > tex1::set_blocks(own)) worst = std::max(worst, tex1::set_blocks(f) - tex1::set_blocks(own));
                } catch (const std::exception& x) {
                    d = x.what();
                }
                if (!d.empty() && ++failed <= 20) std::printf("  %s slot %d set %x: %s\n", e.path.c_str(), slot, off, d.c_str());
            }
        }
    }
    std::printf("  %zu sets, %zu differ; GS blocks %llu as on the disc, %llu laid out afresh (at most %u more in a set)\n", sets,
                failed, (unsigned long long)blocks, (unsigned long long)blocks_afresh, worst);
    CHECK(sets > 1000);
    CHECK(failed == 0);
}
