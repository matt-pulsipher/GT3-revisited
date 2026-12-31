#pragma once

// GT3's course for Lua HUD mods (overlay::CourseSheet), from the road and the race on it.

#include "overlay/overlay.h"
#include "sim/exact/race.h"
#include "track/track.h"

#include <memory>

namespace gt3r::race {

// `in`: the race's, for its sector lines and its section.
std::shared_ptr<const overlay::CourseSheet> course_sheet(const track::Track& track, const sim::exact::RaceFlowInputs& in,
                                                         const sim::exact::AiCourse& ai);

} // namespace gt3r::race
