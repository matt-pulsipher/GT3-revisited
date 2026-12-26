#include "game/course_package.h"

#include "base/sha256.h"
#include "formats/course/course_glb.h"
#include "formats/course/course_recipe.h"
#include "formats/model/gtm1.h"
#include "track/track.h"
#include "vfs/vfs.h"

#include <algorithm>

namespace gt3r::game {
namespace {

// A file used for one part contributes only its slots. A partial source still needs
// the container's identifying slot 1 tag, even when no scenery will be read from it.
void prepare(CourseInput& input, const std::string& key, const Vfs& vfs, const std::string& label) {
    std::vector<int> slots;
    if (key == "like") slots = {course::kSlotEnv};
    else if (const auto* part = course::course_part_role(key)) slots = part->slots;
    else if (key != "base") throw FormatError("unknown course part");

    std::array<Bytes, course::kSlotCount> sections;
    if (has_magic(input.course, "glTF")) {
        const auto mounted = vfs.read(course_file_path(vfs, label));
        if (!mounted) throw FormatError("cannot read the course");
        const auto file = course::CourseFile::parse(*mounted);
        sections = course::course_sections_from_glb(input.course, slots, nullptr, file.section(*mounted, course::kSlotScenery));
    } else {
        if (!course::CourseFile::looks_like_course(input.course)) throw FormatError("not a course file");
        if (slots.empty()) return;
        sections = course::sections_of(input.course);
    }
    if (!slots.empty()) {
        for (int i = 0; i < course::kSlotCount; ++i)
            if (std::find(slots.begin(), slots.end(), i) == slots.end()) sections[size_t(i)].clear();
        if (sections[course::kSlotScenery].empty()) sections[course::kSlotScenery] = {'G', 'T', 'M', '1'};
    }
    input.course = course::write_course_file(sections);
}

std::string check(const Vfs& vfs, const std::string& label, const IniDocument& ini, const CourseFileReader& file) {
    const auto surface = ini.get("course", "surface").value_or("tarmac");
    if (surface != "tarmac" && surface != "dirt") throw FormatError("invalid course surface");
    if (surface == "dirt" && course::course_conditions(ini).wet.value_or(false)) throw FormatError("wet dirt course");
    Bytes data;
    if (file) {
        course::RecipeSources s;
        s.course = [&](const std::string& l) { return vfs.read(course_file_path(vfs, l)); };
        s.file = file;
        data = course::build_course_recipe(ini, label, s);
    } else {
        auto local = vfs.read(course_file_path(vfs, label));
        if (!local) throw FormatError("missing course file");
        data = std::move(*local);
    }
    const auto cf = course::CourseFile::parse(data);
    const ByteSpan road = cf.section(data, course::kSlotRoad);
    if (file) {
        const auto track = track::Track::from_course_file(data, label);
        if (!(track->length() > 0 && track->length() < 1e6f) || track->road().grid.empty()) throw FormatError("missing road or grid");
        const ByteSpan scenery = cf.section(data, course::kSlotScenery);
        if (!gtm1::Gtm1::is_gtm1(scenery)) throw FormatError("missing course scenery");
        gtm1::Gtm1::parse(scenery);
    }
    return sha256_hex(road);
}

} // namespace

const CourseFormat& gt3_course_format() {
    static const CourseFormat format{"", false, prepare, check};
    return format;
}

} // namespace gt3r::game
