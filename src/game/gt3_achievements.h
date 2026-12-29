#pragma once

#include "achievements/client.h"
#include "disc/region.h"
#include "sim/exact/car_record.h"

#include <span>

namespace gt3r {
struct DiscInfo;
namespace sim::exact {
struct RaceFlow;
struct RaceSetup;
}
}

namespace gt3r::game {

struct GameState;

// The game owns all data for a tick. Only the game-visible values are copied
// into the PS2 address space read by the published RetroAchievements set.
struct AchievementRace {
    std::string_view event, course;
    const sim::exact::RaceSetup& setup;
    std::span<const sim::exact::Car> cars;
    const sim::exact::RaceFlow& flow;
    u32 paint = 0xffffffff;
    int arcade_garage = -1;
    int license_slot = -1, best_medal = -1;
    bool championship = false, grid = false, license = false, finished = false, mph = false;
    int position = 0, laps = 0, completed = 0;
    double lap_time = 0, last_lap = -1, since_finish = 0;
    float speed_kmh = 0;
};

ra::Client::Init gt3_achievements(const DiscInfo& info);
void gt3_menu(ra::Memory& m, Region region, const GameState* save, std::string_view event, bool championship, bool gt_menu);
void gt3_race(ra::Memory& m, Region region, const GameState* save, const AchievementRace& race);

} // namespace gt3r::game
