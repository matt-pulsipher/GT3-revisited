// Writing GTM1 blocks: a block taken apart (gtm1::source_of) and written again holds the same parts and builds the
// same model. Synthetic data, plus every model of every course on the disc.

#include "test_framework.h"
#include "model_diff.h"

#include "formats/course/course_file.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"

#include <cstdio>
#include <cstring>

using namespace gt3r;

namespace {

// The options a course layer is built with (course_model.cpp), all passes kept.
gtm1::Options course_options(int texture_lod) {
    gtm1::Options o;
    o.run.texture_lod = texture_lod;
    o.reflection = o.road_sheen = o.course_env_maps = o.frame_alpha = true;
    o.alpha_test = o.gs_state = o.node_fog = true;
    return o;
}

// What differs between block `a` and `b` written from a's parts (empty: nothing).
std::string block_diff(ByteSpan a, const Bytes& b) {
    const gtm1::Gtm1 ga = gtm1::Gtm1::parse(a), gb = gtm1::Gtm1::parse(b);
    if (!(gtm1::source_of(ga) == gtm1::source_of(gb))) return "parts";
    if (ga.animators.size() != gb.animators.size()) return "animators";
    for (int lod = 0; lod < 2; ++lod) {
        for (u32 n = 0; n < ga.nodes.size(); ++n) {
            gtm1::RunParams p;
            p.texture_lod = lod;
            std::vector<gtm1::Draw> x = ga.run(n, p), y = gb.run(n, p);
            for (gtm1::Draw& d : x) d.op = 0;
            for (gtm1::Draw& d : y) d.op = 0;
            if (x != y) return "node " + std::to_string(n) + " draws";
        }
        const std::string d = test::model_diff(gtm1::build_model(ga, course_options(lod), "m"),
                                               gtm1::build_model(gb, course_options(lod), "m"));
        if (!d.empty()) return "texture LOD " + std::to_string(lod) + ": " + d;
    }
    return {};
}

} // namespace

// One node drawing one chunk of two packets: written, parsed and decoded back.
TEST(gtm1_write_synthetic) {
    gtm1::Source s;
    gtm1::SourceNode n;
    n.sphere = {1, 2, 3, 4};
    gtm1::SourceOp box{0x0A, Bytes(1 + 12, 0)}, end{0x00, {}};
    box.operands[0] = 1;
    box.skip_to = 3;
    n.program = {box, gtm1::SourceOp{0x04, {0}}, gtm1::SourceOp{0x0B, {}}, end};
    s.nodes.push_back(n);
    gtm1::SourceChunk c;
    for (int k = 0; k < 2; ++k) {
        gtm1::SourcePacket p;
        p.mat = u16(0x201 + k);
        p.gif = {0x8000u, 0x3C << 15 | 1 << 14 | 3u << 28, 0x412};
        p.strips = {4};
        for (int i = 0; i < 4; ++i) {
            p.pos.push_back({float(i), float(k), 0.5f});
            p.colors.push_back({u8(0x10 * i), 0x20, 0x80, 0x80});
            p.uv.push_back({0.25f * float(i), 1});
        }
        c.packets.push_back(p);
    }
    s.chunks.push_back(c);
    s.materials.push_back(Bytes(0x50, 0));
    const Bytes b = gtm1::write_gtm1(s);
    const gtm1::Gtm1 g = gtm1::Gtm1::parse(b);
    CHECK(gtm1::source_of(g) == s);
    CHECK(g.chunks.size() == 1 && g.chunks[0].vertex_count == 8 && g.chunks[0].triangle_count == 4);
    const std::vector<gtm1::Draw> d = g.run(0);
    CHECK(d.size() == 1 && d[0].chunk == 0);
    const gtm1::DecodedPacket p = g.decode_packet(g.chunks[0].packets[1]);
    CHECK(p.vertices.size() == 4 && p.vertices[3].pos[0] == 3 && p.vertices[3].pos[1] == 1 && p.tag.nloop == 4 && p.prim.tme);
}

// Every GTM1 block of every course on the disc: taken apart and written again, the same parts, the same draws and the
// same model at both texture LODs.
TEST(gtm1_write_round_trip_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t blocks = 0, failed = 0;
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
            ++blocks;
            std::string d;
            try {
                d = block_diff(s, gtm1::write_gtm1(gtm1::source_of(gtm1::Gtm1::parse(s))));
            } catch (const std::exception& x) {
                d = x.what();
            }
            if (!d.empty()) {
                if (++failed <= 20) std::printf("  %s slot %d: %s\n", e.path.c_str(), slot, d.c_str());
            }
        }
    }
    std::printf("  %zu blocks, %zu differ\n", blocks, failed);
    CHECK(blocks > (test::course_dir(disc) == "courses/" ? 400u : 1000u)); // NTSC-J: one region's courses
    CHECK(failed == 0);
}
