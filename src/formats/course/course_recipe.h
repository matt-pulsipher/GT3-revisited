#pragma once

// Course recipes (docs/MODDING.md "Course recipes"): a mod course's INI file naming the course it starts from (`base`,
// a course's label, or else the mod's own course file), the parts taken from other courses or files (`[parts]`) and
// the conditions (`[conditions]`: a wet or dry road, with the road reflection's settings of a course named by `like`).
// The result is a course file like the disc's: the game builds it when the mod loads (vfs/vfs.h), and
// `gt3tool course-recipe` writes it.
//
// A part is a group of sections that only work together (a model and its visibility lists; the road and what is laid
// out along it): CoursePartRole. Sections the recipe does not name stay the start's, byte for byte, so a recipe that
// only names its base gives that course's file unchanged.

#include "base/bytes.h"
#include "base/config.h"
#include "formats/course/course_file.h"

#include <functional>
#include <optional>
#include <string>
#include <vector>

namespace gt3r::course {

// A part of a course: its key in [parts] and the slots it covers (docs/formats/course.md "Container").
struct CoursePartRole {
    const char* name;
    std::vector<int> slots;
};
// scenery (1-4, 7, 29: the model, its visibility lists and lamp glows, which name its nodes), reflection_scenery
// (5, 6), road_reflection (9, 10, 13, 14, 25), sky (21, 23, 24), backdrop (22), smoke (26), road (27, 28, 31, 33, 34,
// 36: the road, walls, checkpoints, start grid and rigid bodies with their types, the AI lines, the map, the replay
// cameras and the licence course line), billboards (30), environment (32), ambience (35), driver_params (37-40).
const std::vector<CoursePartRole>& course_part_roles();
const CoursePartRole* course_part_role(std::string_view name);

// The road condition of [conditions]: `road = wet | dry`, `like = <course label>`.
struct CourseConditions {
    std::optional<bool> wet;  // road = wet (true) / dry (false); unset: the road as it is
    std::string like;         // a course whose road reflection settings (Env0) the course takes
};
// [conditions] of a recipe. Throws FormatError on a road value other than wet or dry, and on keys it does not know.
CourseConditions course_conditions(const IniDocument& ini);

// A mod course's INI (courses/<label>.ini) as every reader of one takes it: without the comments after its values
// ("road = wet  ; or dry"; a ';' or '#' after a space). load_course_ini: nullopt when the file cannot be read.
IniDocument parse_course_ini(std::string_view text);
std::optional<IniDocument> load_course_ini(const std::string& path);

// An INI is a recipe when it has [course] base, [parts] or [conditions].
bool is_course_recipe(const IniDocument& ini);

// Where a recipe's pieces come from.
struct RecipeSources {
    // A course file by its label, as the game reads it (unpacked); nullopt when there is none.
    std::function<std::optional<Bytes>(const std::string& label)> course;
    // A file of the mod by its path from the mod's folder ("parts/sky.glb"); nullopt when there is none.
    std::function<std::optional<Bytes>(const std::string& path)> file;
};

// A part's or the base's value: a course's label, or a file of the mod (a value with a '.' or '/' in it) holding a
// course .glb (course_glb.h: the part's sections are made from it as `gt3tool course-import` makes them) or a
// course file.
bool recipe_value_is_file(std::string_view value);

// The course file of recipe `ini` for the mod course `label`: the start (`base`, else the mod's own course file at
// files/courses/US/<label>), each part's slots replaced by its source's (absent where the source has none), then the
// conditions: road = wet / dry sets / clears the wet flag (0x02) of every road triangle, and `like` copies its
// course's road reflection settings into Env0 (+0x10 bits 16 and 17, +0xC10..+0xC57, +0xE60..+0xE7F). Throws
// FormatError naming what is wrong (an unknown part, a source that is missing or not a course, a base given with a
// course file of its own, ...).
Bytes build_course_recipe(const IniDocument& ini, const std::string& label, const RecipeSources& sources);

// A GTRW block (slot 28) with every triangle's wet flag (0x02) set (`wet`) or cleared, every other byte as it was.
Bytes gtrw_with_wet_road(ByteSpan gtrw, bool wet);
// An Env0 block (slot 32) with the road reflection settings of `like` (another course's Env0), every other byte as it
// was.
Bytes env0_with_road_reflection(ByteSpan env0, ByteSpan like);

} // namespace gt3r::course
