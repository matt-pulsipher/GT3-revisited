#include "formats/course/course_fit.h"

#include "formats/course/course_glb.h"
#include "formats/course/course_textures.h"
#include "formats/model/gtm1.h"
#include "formats/model/gtm1_writer.h"
#include "formats/tex1.h"
#include "formats/tex1_writer.h"
#include "formats/texture_pack.h"

#include <algorithm>
#include <map>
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

u32 bits_of(u32 psm) {
    switch (psm) {
    case u32(Psm::CT16):
    case u32(Psm::CT16S): return 16;
    case u32(Psm::T8):
    case u32(Psm::T8H): return 8;
    case u32(Psm::T4):
    case u32(Psm::T4HL):
    case u32(Psm::T4HH): return 4;
    default: return 32;
    }
}

constexpr u32 kSmallest = 8; // a side not shrunk past

struct Set {
    size_t slot = 0;
    u32 blob = 0;
    bool in_block = false; // a GTM1 block's (else the section is the set)
    tex1::Source source;
    Bytes bytes;
    u32 blocks = 0;
    bool changed = false;
    std::vector<scene::Texture> decoded; // as the file held them
};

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

Fit fit_to_ps2(std::array<Bytes, kSlotCount>& sections, const Ps2Limits& limits,
               const std::array<const scene::Model*, kSlotCount>& sources) {
    Fit fit;
    std::vector<Set> sets;
    for (size_t slot = 0; slot < kSlotCount; ++slot) {
        std::optional<gtm1::Gtm1> block;
        for (const auto& [blob, span] : sets_of(sections[slot], block)) {
            Set s;
            s.slot = slot, s.blob = blob, s.in_block = block.has_value();
            s.bytes.assign(span.begin(), span.end());
            s.bytes.resize(std::min<size_t>(s.bytes.size(), rd32(s.bytes, 0x0C))); // the set alone (its file size)
            s.blocks = tex1::set_blocks(s.bytes);
            sets.push_back(std::move(s));
        }
    }
    // A texture's picture: the source model's, else the texture as the file holds it.
    auto name_of = [](const Set& s, size_t r) { return "set" + std::to_string(s.blob) + "_" + std::to_string(r); };
    auto picture_of = [&](Set& s, size_t r) -> const scene::Texture* {
        if (const scene::Model* m = sources[s.slot])
            for (const scene::Texture& t : m->textures)
                if (t.name == name_of(s, r) && t.width && t.height && t.rgba.size() == size_t(t.width) * t.height) return &t;
        if (s.decoded.empty()) gtm1::decode_texture_set(s.bytes, s.decoded, "set" + std::to_string(s.blob) + "_", 0, nullptr, false);
        return r < s.decoded.size() ? &s.decoded[r] : nullptr;
    };
    auto prepared = [&](Set& s) -> tex1::Source& {
        if (s.source.textures.empty()) {
            if (s.decoded.empty()) // (the textures as they were, before any is shrunk)
                gtm1::decode_texture_set(s.bytes, s.decoded, "set" + std::to_string(s.blob) + "_", 0, nullptr, false);
            s.source = tex1::source_of(s.bytes);
        }
        return s.source;
    };

    size_t file = write_course_file(sections).size();
    std::set<std::string> given_up;
    for (;;) {
        // The limits passed and the sets each concerns.
        std::vector<std::pair<std::string, std::vector<size_t>>> over;
        std::map<size_t, u32> slot_sum;
        u32 total = 0;
        for (size_t i = 0; i < sets.size(); ++i) {
            slot_sum[sets[i].slot] += sets[i].blocks, total += sets[i].blocks;
            if (limits.set_blocks && sets[i].blocks > limits.set_blocks)
                over.push_back({slot_name(sets[i].slot) + " texture set " + std::to_string(sets[i].blob) + ": " +
                                    std::to_string(sets[i].blocks) + " GS blocks, the disc's largest " + std::to_string(limits.set_blocks),
                                {i}});
        }
        for (const auto& [slot, sum] : slot_sum)
            if (limits.slot_blocks[slot] && sum > limits.slot_blocks[slot]) {
                std::vector<size_t> in;
                for (size_t i = 0; i < sets.size(); ++i)
                    if (sets[i].slot == slot) in.push_back(i);
                over.push_back({slot_name(slot) + ": its texture sets take " + std::to_string(sum) + " GS blocks, the disc's most " +
                                    std::to_string(limits.slot_blocks[slot]),
                                in});
            }
        std::vector<size_t> every(sets.size());
        for (size_t i = 0; i < sets.size(); ++i) every[i] = i;
        if (limits.course_blocks && total > limits.course_blocks)
            over.push_back({"the course's texture sets take " + std::to_string(total) + " GS blocks, the disc's most " +
                                std::to_string(limits.course_blocks),
                            every});
        if (limits.file_size && file > limits.file_size)
            over.push_back({"the course file is " + std::to_string(file) + " bytes, the disc's largest " + std::to_string(limits.file_size), every});
        std::erase_if(over, [&](const auto& o) { return given_up.count(o.first.substr(0, o.first.find(':'))) != 0; });
        if (over.empty()) break;
        // The largest texture that can shrink, among the sets of the first limit passed.
        size_t best_set = 0, best_rec = 0;
        u64 best = 0;
        for (size_t i : over.front().second) {
            const tex1::Source& src = prepared(sets[i]);
            for (size_t r = 0; r < src.textures.size(); ++r) {
                const tex1::Texture& t = src.textures[r];
                if (t.width <= kSmallest && t.height <= kSmallest) continue;
                const u64 bytes = u64(t.width) * t.height * bits_of(t.psm);
                if (bytes > best) best = bytes, best_set = i, best_rec = r;
            }
        }
        if (!best) {
            fit.warnings.push_back(over.front().first);
            given_up.insert(over.front().first.substr(0, over.front().first.find(':')));
            continue;
        }
        Set& s = sets[best_set];
        tex1::Source& src = s.source;
        tex1::Texture& t = src.textures[best_rec];
        const scene::Texture* pic = picture_of(s, best_rec);
        const u32 tw = t.width > kSmallest ? t.width / 2 : t.width, th = t.height > kSmallest ? t.height / 2 : t.height;
        encode_texture(t, src, pic->rgba.vec(), pic->width, pic->height, tw, th, false);
        for (tex1::Texture& x : src.textures) x.place.reset();
        const size_t before = s.bytes.size();
        s.bytes = tex1::write_tex1(src);
        s.blocks = tex1::set_blocks(s.bytes);
        s.changed = true;
        file = file + s.bytes.size() - before;
        ++fit.shrunk;
    }

    // The sets back into their sections.
    std::map<size_t, gtm1::Source> blocks;
    for (const Set& s : sets) {
        if (!s.changed) continue;
        if (!s.in_block) {
            sections[s.slot] = s.bytes;
            continue;
        }
        auto it = blocks.find(s.slot);
        if (it == blocks.end()) it = blocks.emplace(s.slot, gtm1::source_of(gtm1::Gtm1::parse(sections[s.slot]))).first;
        it->second.texsets.at(s.blob) = s.bytes;
    }
    for (auto& [slot, src] : blocks) sections[slot] = gtm1::write_gtm1(src);
    if (limits.file_size && write_course_file(sections).size() > limits.file_size && !given_up.count("the course file is"))
        fit.warnings.push_back("the course file is larger than the disc's largest");

    // The pictures bigger than their textures.
    std::set<u64> keys;
    for (Set& s : sets) {
        if (!sources[s.slot] && !s.changed) continue;
        std::vector<scene::Texture> now;
        gtm1::decode_texture_set(s.bytes, now, "set" + std::to_string(s.blob) + "_", 0, nullptr, false);
        for (size_t r = 0; r < now.size(); ++r) {
            const scene::Texture* pic = picture_of(s, r);
            if (!pic || (pic->width <= now[r].width && pic->height <= now[r].height)) continue;
            const u64 key = texture_pack::key_of(now[r].width, now[r].height, now[r].rgba.data());
            if (keys.insert(key).second)
                fit.pictures.push_back({key, slot_name(s.slot) + " " + name_of(s, r), pic->width, pic->height, pic->rgba.vec()});
        }
    }
    return fit;
}

} // namespace gt3r::course
