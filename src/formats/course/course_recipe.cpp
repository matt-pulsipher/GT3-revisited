#include "formats/course/course_recipe.h"

#include "formats/course/course_glb.h"
#include "formats/course/road_glb.h"

#include <algorithm>
#include <cstring>

namespace gt3r::course {

namespace {

constexpr u16 kWetFlag = 0x02; // GTRW triangle flag: the wet surfaces (docs/formats/course.md "GTRW: road surface")

// The Env0 bytes of the road reflection pass (docs/formats/course.md "Env0"): +0x10 bits 16 (mirrored cars) and 17
// (lamp streaks), the pass block +0xC10..+0xC57 and the streaks +0xE60..+0xE7F.
constexpr u32 kReflectionFlags = 0x30000;
constexpr std::pair<size_t, size_t> kReflectionRanges[] = {{0xC10, 0xC58}, {0xE60, 0xE80}};

bool has_magic_glb(ByteSpan d) { return d.size() >= 4 && std::memcmp(d.data(), "glTF", 4) == 0; }

} // namespace

const std::vector<CoursePartRole>& course_part_roles() {
    static const std::vector<CoursePartRole> roles = {
        {"scenery", {1, 2, 3, 4, 7, 29}},
        {"reflection_scenery", {5, 6}},
        {"road_reflection", {9, 10, 13, 14, 25}},
        {"sky", {21, 23, 24}},
        {"backdrop", {22}},
        {"smoke", {26}},
        {"road", {27, 28, 31, 33, 34, 36}},
        {"billboards", {30}},
        {"environment", {32}},
        {"ambience", {35}},
        {"driver_params", {37, 38, 39, 40}},
    };
    return roles;
}

const CoursePartRole* course_part_role(std::string_view name) {
    for (const CoursePartRole& r : course_part_roles())
        if (name == r.name) return &r;
    return nullptr;
}

CourseConditions course_conditions(const IniDocument& ini) {
    CourseConditions c;
    const IniDocument::Section* s = ini.find("conditions");
    if (!s) return c;
    for (const auto& [key, value] : s->entries) {
        if (key == "road") {
            const std::string v = to_lower(value);
            if (v == "wet") c.wet = true;
            else if (v == "dry") c.wet = false;
            else throw FormatError("[conditions] road is wet or dry, not '" + value + "'");
        } else if (key == "like") {
            c.like = value;
        } else {
            throw FormatError("[conditions] has no key '" + key + "' (road, like)");
        }
    }
    return c;
}

IniDocument parse_course_ini(std::string_view text) {
    IniDocument ini = IniDocument::parse(text);
    ini.drop_value_comments();
    return ini;
}

std::optional<IniDocument> load_course_ini(const std::string& path) {
    std::optional<IniDocument> ini = IniDocument::load(path);
    if (ini) ini->drop_value_comments();
    return ini;
}

bool is_course_recipe(const IniDocument& ini) {
    return ini.get("course", "base").has_value() || ini.find("parts") || ini.find("conditions");
}

bool recipe_value_is_file(std::string_view value) { return value.find_first_of("./\\") != std::string_view::npos; }

Bytes gtrw_with_wet_road(ByteSpan gtrw, bool wet) {
    RoadMesh road = gtrw_road_mesh(gtrw);
    for (RoadMesh::Triangle& t : road.triangles) t.flags = wet ? u16(t.flags | kWetFlag) : u16(t.flags & ~kWetFlag);
    return gtrw_with_road_mesh(gtrw, road);
}

Bytes env0_with_road_reflection(ByteSpan env0, ByteSpan like) {
    for (ByteSpan e : {env0, like})
        if (e.size() < kReflectionRanges[1].second || std::memcmp(e.data(), "Env0", 4) != 0)
            throw FormatError("not an Env0 block");
    Bytes out(env0.begin(), env0.end());
    wr32(out, 0x10, (rd32(env0, 0x10) & ~kReflectionFlags) | (rd32(like, 0x10) & kReflectionFlags));
    for (auto [from, to] : kReflectionRanges) std::copy(like.begin() + from, like.begin() + to, out.begin() + from);
    return out;
}

Bytes build_course_recipe(const IniDocument& ini, const std::string& label, const RecipeSources& sources) {
    // A course file of a course label, or of a file of the mod (a course file or a course .glb: `slots` from it).
    auto course_of = [&](const std::string& value, const char* what) -> Bytes {
        if (recipe_value_is_file(value)) {
            std::optional<Bytes> f = sources.file ? sources.file(value) : std::nullopt;
            if (!f) throw FormatError(std::string(what) + ": the mod has no file " + value);
            return std::move(*f);
        }
        std::optional<Bytes> c = sources.course ? sources.course(value) : std::nullopt;
        if (!c) throw FormatError(std::string(what) + ": there is no course '" + value + "'");
        return std::move(*c);
    };
    // (A .glb's models of its own take their draw settings from the course's scenery so far: plain_like.)
    auto sections_of_source = [&](const Bytes& data, const std::string& value, const std::string& what,
                                  const std::vector<int>& slots, ByteSpan plain_like = {}) {
        if (has_magic_glb(data)) {
            try {
                return course_sections_from_glb(data, slots, nullptr, plain_like);
            } catch (const std::exception& e) {
                throw FormatError(what + ": " + value + " (" + e.what() + ")");
            }
        }
        if (!CourseFile::looks_like_course(data)) throw FormatError(what + ": " + value + " is not a course file or a course .glb");
        return sections_of(data);
    };

    // The start: the base, or the mod's own course file.
    const std::optional<std::string> base = ini.get("course", "base");
    const std::string own_path = "files/courses/US/" + label;
    std::optional<Bytes> own = sources.file ? sources.file(own_path) : std::nullopt;
    std::array<Bytes, kSlotCount> sections;
    if (base) {
        if (base->empty()) throw FormatError("base is empty");
        if (own) throw FormatError("base is " + *base + " and the mod has a course file of its own (" + own_path + "): keep one");
        sections = sections_of_source(course_of(*base, "base"), *base, "base", {});
    } else {
        if (!own) throw FormatError("no base and no course file: name a course with base = <label>, or put one at " + own_path);
        sections = sections_of_source(*own, own_path, "course file", {});
    }

    // The parts, in the order given.
    if (const IniDocument::Section* parts = ini.find("parts"))
        for (const auto& [key, value] : parts->entries) {
            const CoursePartRole* role = course_part_role(key);
            if (!role) {
                std::string names;
                for (const CoursePartRole& r : course_part_roles()) names += std::string(names.empty() ? "" : ", ") + r.name;
                throw FormatError("[parts] has no part '" + key + "' (" + names + ")");
            }
            if (value.empty()) throw FormatError("[parts] " + key + " is empty");
            const std::string what = "[parts] " + key;
            const std::array<Bytes, kSlotCount> from =
                sections_of_source(course_of(value, what.c_str()), value, what, role->slots, sections[kSlotScenery]);
            for (int slot : role->slots) sections[size_t(slot)] = from[size_t(slot)];
        }

    // The conditions.
    const CourseConditions c = course_conditions(ini);
    if (c.wet) {
        if (sections[kSlotRoad].empty()) throw FormatError("[conditions] road: the course has no road (slot 28)");
        sections[kSlotRoad] = gtrw_with_wet_road(sections[kSlotRoad], *c.wet);
    }
    if (!c.like.empty()) {
        const Bytes like = course_of(c.like, "[conditions] like");
        if (!CourseFile::looks_like_course(like)) throw FormatError("[conditions] like: " + c.like + " is not a course file");
        const CourseFile f = CourseFile::parse(like);
        if (sections[kSlotEnv].empty() || f.section(like, kSlotEnv).empty())
            throw FormatError("[conditions] like: a course without an environment block (slot 32)");
        sections[kSlotEnv] = env0_with_road_reflection(sections[kSlotEnv], f.section(like, kSlotEnv));
    }
    return write_course_file(sections);
}

} // namespace gt3r::course
