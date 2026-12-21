#include "formats/course/course_weather.h"

#include "base/bytes.h"

#include <cstdlib>

namespace gt3r::course {

namespace {

// A number 0..1 written as the whole value ("0.4", "1"); nullopt otherwise.
std::optional<float> share(const std::string& v) {
    if (v.empty()) return std::nullopt;
    char* end = nullptr;
    const float f = std::strtof(v.c_str(), &end);
    if (end != v.c_str() + v.size() || !(f >= 0.0f && f <= 1.0f)) return std::nullopt;
    return f;
}

} // namespace

CourseWeather course_weather(const IniDocument& ini) {
    CourseWeather w;
    const IniDocument::Section* s = ini.find("weather");
    if (!s) return w;
    for (const auto& [key, value] : s->entries) {
        const std::string v = to_lower(value);
        if (key == "rain") {
            if (v == "off") w.rain = 0;
            else if (v == "light") w.rain = 0.35f;
            else if (v == "heavy") w.rain = 1;
            else if (const std::optional<float> f = share(v)) w.rain = *f;
            else throw FormatError("[weather] rain is off, light, heavy or a number from 0 to 1, not '" + value + "'");
        } else if (key == "lightning") {
            if (v == "on") w.lightning = true;
            else if (v == "off") w.lightning = false;
            else throw FormatError("[weather] lightning is on or off, not '" + value + "'");
        } else if (key == "darkness") {
            const std::optional<float> f = share(v);
            if (!f) throw FormatError("[weather] darkness is a number from 0 to 1, not '" + value + "'");
            w.darkness = *f;
        } else {
            throw FormatError("[weather] has no key '" + key + "' (rain, lightning, darkness)");
        }
    }
    return w;
}

} // namespace gt3r::course
