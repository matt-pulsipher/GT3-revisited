#pragma once

#include <string_view>

namespace gt3r::race {

enum class StartChoice { Default, Standing, Rolling };

constexpr StartChoice start_choice(std::string_view key) {
    if (key == "standing") return StartChoice::Standing;
    if (key == "rolling") return StartChoice::Rolling;
    return StartChoice::Default;
}

constexpr const char* start_key(StartChoice choice) {
    return choice == StartChoice::Standing ? "standing" : choice == StartChoice::Rolling ? "rolling" : "default";
}

// A recorded type 3 with a speed is a flying start, not the endurance run-up.
constexpr StartChoice recorded_start(int type, int speed) {
    if (!speed && type == 2) return StartChoice::Standing;
    if (!speed && type == 3) return StartChoice::Rolling;
    return StartChoice::Default;
}

} // namespace gt3r::race
