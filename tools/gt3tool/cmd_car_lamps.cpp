// gt3tool car-lamps: a car's lamps as a mod car's [lamps] section (race/car_lamp_list.h, docs/MODDING.md
// "Lamps"), in the frame of a glTF body standing where the car does.
//
//   gt3tool car-lamps <iso> <label>

#include "tool.h"

#include "formats/model/car_model.h"
#include "formats/model/wheel_spec.h"
#include "game/data/car_database.h"
#include "race/car_lamp_list.h"
#include "vfs/vfs.h"

#include <cstdio>

namespace gt3r::tool {

namespace {

int cmd_car_lamps(Disc& disc, const Args& a) {
    Vfs vfs(&disc.volume());
    data::CarDatabase db;
    if (!db.load(vfs)) {
        std::fprintf(stderr, "car database: %s\n", db.player_error().c_str());
        return 1;
    }
    const data::Car* car = db.car(a[0]);
    const std::string model = car ? db.model_of(*car) : "";
    if (model.empty()) {
        std::fprintf(stderr, "%s: no such car\n", a[0].c_str());
        return 1;
    }
    const std::optional<Bytes> file = vfs.read("cars/day/" + model);
    if (!file || !CarFile::is_car(*file)) {
        std::fprintf(stderr, "%s: no model cars/day/%s\n", a[0].c_str(), model.c_str());
        return 1;
    }
    const race::CarLampSet set = race::CarLampSet::parse(CarFile::parse(*file).info);
    std::printf("; %s (cars/day/%s): its lamps for a glTF body standing where it does\n%s", a[0].c_str(), model.c_str(),
                race::format_lamps(race::lamp_defs(set), body_frame_height(db, a[0])).c_str());
    return 0;
}

} // namespace

GT3TOOL_COMMAND(car_lamps, "car-lamps", "<label>", "print a car's lamps as a mod car's [lamps] section", 1, cmd_car_lamps);

} // namespace gt3r::tool
