// The CPU cars' skills as GT3's arcade races have them (app/opponent_grid.h).

#include "app/opponent_grid.h"

#include "game/data/car_database.h"
#include "sim/exact/race_inputs.h"

namespace gt3r {

std::string OpponentGrid::skill_race(int skill, bool dirt) {
    static const char kLevel[] = "ENHP";
    return std::string("A") + kLevel[std::clamp(skill, 0, kSkills - 1)] + (dirt ? "AD" : "ST") + "0001";
}

std::optional<std::array<u8, 16>> OpponentGrid::skill_driver(const data::CarDatabase& db, int skill, bool dirt) {
    const data::Event* ev = db.event(skill_race(skill, dirt));
    if (!ev || ev->bytes.size() < 0x1F4) return std::nullopt;
    return sim::exact::driver_overrides(sim::exact::race_config(ev->bytes));
}

} // namespace gt3r
