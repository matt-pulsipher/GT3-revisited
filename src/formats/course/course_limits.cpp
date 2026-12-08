#include "formats/course/course_limits.h"

#include "formats/course/course_glb.h"
#include "formats/model/gtm1.h"
#include "formats/tex1.h"
#include "formats/tex1_writer.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <optional>
#include <set>

namespace gt3r::course {

namespace {

// The Tex1 sets of a section: a GTM1 block's (by blob), or the section itself.
std::vector<std::pair<u32, ByteSpan>> sets_of(const Bytes& section, std::optional<gtm1::Gtm1>& block) {
    std::vector<std::pair<u32, ByteSpan>> out;
    if (gtm1::Gtm1::is_gtm1(section)) {
        block = gtm1::Gtm1::parse(section);
        for (size_t b = 0; b < block->texsets.size(); ++b) {
            ByteSpan sub = block->data.subspan(block->texsets[b]);
            if (Tex1::is_tex1(sub)) out.push_back({u32(b), sub});
        }
    } else if (Tex1::is_tex1(section)) {
        out.push_back({0, ByteSpan(section)});
    }
    return out;
}

std::string slot_name(size_t slot) {
    for (const CourseLayer& l : kCourseLayers)
        if (size_t(l.slot) == slot) return l.name;
    return "slot " + std::to_string(slot);
}

} // namespace

void Ps2Limits::add(ByteSpan course) {
    const std::array<Bytes, kSlotCount> sections = sections_of(course);
    u32 total = 0;
    for (size_t slot = 0; slot < kSlotCount; ++slot) {
        std::optional<gtm1::Gtm1> block;
        u32 sum = 0;
        for (const auto& [blob, set] : sets_of(sections[slot], block)) {
            const u32 n = tex1::set_blocks(set);
            set_blocks = std::max(set_blocks, n), sum += n;
        }
        slot_blocks[slot] = std::max(slot_blocks[slot], sum), total += sum;
    }
    course_blocks = std::max(course_blocks, total);
    file_size = std::max(file_size, course.size());
}

Ps2Report check_ps2_limits(const std::array<Bytes, kSlotCount>& sections, const Ps2Limits& limits,
                           const std::array<const scene::Model*, kSlotCount>& sources) {
    Ps2Report report;
    auto warn = [&](std::string w) { report.warnings.push_back(std::move(w)); };
    u32 total = 0;
    for (size_t slot = 0; slot < kSlotCount; ++slot) {
        std::optional<gtm1::Gtm1> block;
        u32 sum = 0;
        for (const auto& [blob, set] : sets_of(sections[slot], block)) {
            const u32 n = tex1::set_blocks(set);
            sum += n;
            if (limits.set_blocks && n > limits.set_blocks)
                warn(slot_name(slot) + " texture set " + std::to_string(blob) + ": " + std::to_string(n) +
                     " GS blocks, the disc's largest " + std::to_string(limits.set_blocks));
        }
        if (limits.slot_blocks[slot] && sum > limits.slot_blocks[slot])
            warn(slot_name(slot) + ": its texture sets take " + std::to_string(sum) + " GS blocks, the disc's most " +
                 std::to_string(limits.slot_blocks[slot]));
        total += sum;
    }
    if (limits.course_blocks && total > limits.course_blocks)
        warn("the course's texture sets take " + std::to_string(total) + " GS blocks, the disc's most " +
             std::to_string(limits.course_blocks));
    if (const size_t file = write_course_file(sections).size(); limits.file_size && file > limits.file_size)
        warn("the course file is " + std::to_string(file) + " bytes, the disc's largest " + std::to_string(limits.file_size));

    // The pictures bigger than their textures.
    std::set<u64> keys;
    for (size_t slot = 0; slot < kSlotCount; ++slot) {
        const scene::Model* m = sources[slot];
        if (!m) continue;
        std::optional<gtm1::Gtm1> block;
        for (const auto& [blob, set] : sets_of(sections[slot], block)) {
            const std::string prefix = "set" + std::to_string(blob) + "_";
            std::vector<scene::Texture> now;
            gtm1::decode_texture_set(set, now, prefix, 0, nullptr, false);
            for (size_t r = 0; r < now.size(); ++r) {
                const std::string name = prefix + std::to_string(r);
                const scene::Texture* pic = nullptr;
                for (const scene::Texture& t : m->textures)
                    if (t.name == name && t.width && t.height && t.rgba.size() == size_t(t.width) * t.height) pic = &t;
                if (!pic || (pic->width <= now[r].width && pic->height <= now[r].height)) continue;
                const u64 key = texture_pack::key_of(now[r].width, now[r].height, now[r].rgba.data());
                if (keys.insert(key).second)
                    report.pictures.push_back({key, slot_name(slot) + " " + name, pic->width, pic->height, pic->rgba.vec()});
            }
        }
    }
    return report;
}

} // namespace gt3r::course
