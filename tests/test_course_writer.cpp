// Writing course files: the disc's files written again from their sections are the same bytes; with every model
// block and texture set rewritten from its parts (gtm1::source_of, tex1::source_of), a course builds the same scene.

#include "test_framework.h"
#include "model_diff.h"

#include "formats/course/course_file.h"
#include "formats/course/course_model.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "formats/tex1.h"
#include "formats/tex1_writer.h"

#include <cstdio>

using namespace gt3r;

namespace {

// `block` written again from its parts, its texture sets too.
Bytes rewrite_gtm1(ByteSpan block) {
    gtm1::Source s = gtm1::source_of(gtm1::Gtm1::parse(block));
    for (Bytes& t : s.texsets)
        if (Tex1::is_tex1(t)) t = tex1::write_tex1(tex1::source_of(t));
    return gtm1::write_gtm1(s);
}

// Moving nodes as drawn `seconds` after their start, as a model: the meshes with a triangle (as model_diff compares them).
scene::Model drawn(gtm1::AnimatedNodes& n, float seconds) {
    n.update(seconds);
    scene::Model m;
    for (scene::Mesh& x : n.meshes()) {
        std::erase_if(x.primitives, [](const scene::Primitive& p) { return p.index_count < 3; });
        if (!x.primitives.empty() && !x.vertices.empty()) m.meshes.push_back(std::move(x));
    }
    return m;
}

// What differs between the scenes courses `a` and `b` build (empty: nothing).
std::string course_diff(ByteSpan a, ByteSpan b) {
    course::CourseModelOptions all;
    all.scenery2 = all.sky = all.sky_low = all.sky_object = true;
    all.road_reflection = all.road_reflection_mask = all.reflections = all.frame_alpha = true;
    for (const course::CourseModelOptions& o : {course::CourseModelOptions{}, all}) {
        std::vector<gtm1::ClutSet> ca, cb;
        std::vector<gtm1::AnimatedNodes> na, nb;
        const scene::Model ma = course::build_course_model(a, o, "c", &ca, &na);
        const scene::Model mb = course::build_course_model(b, o, "c", &cb, &nb);
        if (std::string d = test::model_diff(ma, mb); !d.empty()) return d;
        if (ca.size() != cb.size()) return "animated sets";
        if (na.size() != nb.size()) return "moving node sets";
        for (size_t i = 0; i < na.size(); ++i) {
            if (na[i].nodes() != nb[i].nodes()) return "moving nodes";
            if (std::string d = test::model_diff(drawn(na[i], 0.5f), drawn(nb[i], 0.5f)); !d.empty()) return "moving " + d;
        }
        for (size_t i = 0; i < ca.size(); ++i) {
            if (ca[i].first != cb[i].first || ca[i].textures.records() != cb[i].textures.records()) return "animated records";
            for (u32 r : ca[i].textures.records())
                if (*ca[i].textures.rgba(r) != *cb[i].textures.rgba(r)) return "animated colours";
        }
    }
    return {};
}

} // namespace

TEST(course_write_sections) {
    std::array<Bytes, course::kSlotCount> s;
    s[1] = Bytes(100, 1), s[28] = Bytes(3, 2);
    const Bytes f = course::write_course_file(s);
    CHECK(f.size() % 64 == 0);
    const course::CourseFile c = course::CourseFile::parse(f);
    CHECK(c.sections().size() == 2);
    CHECK(rd32(f, 4) == course::kSlotCount * 4);
    CHECK(rd32(f, 28 * 4) % 64 == 0);
    const std::array<Bytes, course::kSlotCount> back = course::sections_of(f);
    CHECK(Bytes(back[1].begin(), back[1].begin() + 100) == s[1]);
    CHECK(Bytes(back[28].begin(), back[28].begin() + 3) == s[28]);
}

// Every course file on the disc: written from its sections, the same bytes; with its models and texture sets
// rewritten (one region's files), the same scenes.
TEST(course_write_round_trip_disc) {
    Disc* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    size_t files = 0, rebuilt = 0, failed = 0;
    const std::string dir = test::course_dir(disc);
    const bool one_set = dir == "courses/"; // NTSC-J: one region's courses
    for (const Volume::Entry& e : disc->volume().entries()) {
        if (e.path.rfind("courses/", 0) != 0) continue;
        const Bytes data = disc->volume().read(e);
        if (!course::CourseFile::looks_like_course(data)) continue;
        ++files;
        std::string d;
        try {
            std::array<Bytes, course::kSlotCount> s = course::sections_of(data);
            if (course::write_course_file(s) != data) d = "bytes";
            if (d.empty() && e.path.rfind(dir, 0) == 0) {
                ++rebuilt;
                for (Bytes& b : s) {
                    if (gtm1::Gtm1::is_gtm1(b)) b = rewrite_gtm1(b);
                    else if (Tex1::is_tex1(b)) b = tex1::write_tex1(tex1::source_of(ByteSpan(b).first(rd32(b, 0xC))));
                }
                d = course_diff(data, course::write_course_file(s));
            }
        } catch (const std::exception& x) {
            d = x.what();
        }
        if (!d.empty() && ++failed <= 20) std::printf("  %s: %s\n", e.path.c_str(), d.c_str());
    }
    std::printf("  %zu course files, %zu rebuilt, %zu differ\n", files, rebuilt, failed);
    CHECK(files > (one_set ? 50u : 300u));
    CHECK(rebuilt > 0 && failed == 0);
}
