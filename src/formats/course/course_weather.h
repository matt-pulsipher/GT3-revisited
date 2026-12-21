#pragma once

// The weather of a mod course (docs/MODDING.md "Weather"): the [weather] section of its INI file, effects the race
// draws and plays over the course (race/weather.h): falling rain, lightning with thunder, a darker picture. It is not
// part of the course file: a recipe's course file (course_recipe.h, `gt3tool course-recipe`) is the same with or
// without it, and it changes nothing the cars drive on (a wet road is [conditions] road = wet).

#include "base/config.h"

namespace gt3r::course {

struct CourseWeather {
    float rain = 0;         // rain = off | light | heavy | 0..1: how much rain falls (off 0, light 0.35, heavy 1)
    bool lightning = false; // lightning = off | on: flashes now and then, each with its thunder after it
    float darkness = 0;     // darkness = 0..1: the share of light taken from the picture (0: as the course is)
    bool any() const { return rain > 0 || lightning || darkness > 0; }
    bool operator==(const CourseWeather&) const = default;
};

// [weather] of a course INI (none: no weather). Throws FormatError on a key it does not know and on a value out of
// range or not one of the words.
CourseWeather course_weather(const IniDocument& ini);

} // namespace gt3r::course
