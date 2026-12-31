#include "race/course_sheet.h"

#include "overlay/course_sheet.h"

namespace gt3r::race {

std::shared_ptr<const overlay::CourseSheet> course_sheet(const track::Track& track, const sim::exact::RaceFlowInputs& in,
                                                         const sim::exact::AiCourse& ai) {
    namespace ex = sim::exact;
    auto s = std::make_shared<overlay::CourseSheet>();
    const float length = track.length();
    s->loop = (track.road().header_flag & 0xFF) != 0; // (what CourseQuery wraps by)
    if (in.section) {
        s->start = overlay::on_lap(in.section_start.host(), length);
        s->finish = overlay::on_lap((in.section_start + in.section_length).host(), length);
    } else {
        for (int i = 0; i + 1 < ex::sector_count(in.kind, in.config[1], *in.course); ++i)
            s->sectors.push_back(ex::sector_line(in.kind, in.config[1], in.machine_sectors, *in.course, i).host());
    }
    // The stop line's points: 1 where a pad car on the pit lane's road is taken over, the last but one where it is let go.
    if (const auto& stop = ai.lines[4]; ai.pit_lines && stop.size() >= 4) {
        s->pit_entry = overlay::on_lap(stop[1].dist.host(), length);
        s->pit_exit = overlay::on_lap(stop[stop.size() - 2].dist.host(), length);
    }
    const auto& gates = track.checkpoints();
    if (gates.size() < 2) return s;
    const float from = s->loop ? 0 : std::max(gates.front().distance, 0.f), to = s->loop ? length : std::min(gates.back().distance, length) - 1;
    overlay::course_line(*s, from, to, [&](float d, overlay::CourseSheet::Point& p) {
        const float width = track.width_at(d);
        if (!(width > 0)) return false;
        const sim::Vec3 at = track.point_at(d);
        p = {at.x, at.y, at.z, width};
        return true;
    });
    return s;
}

} // namespace gt3r::race
