#include "render/car_reflections.h"

#include <cctype>

namespace gt3r::render {

const char* car_reflections_word(CarReflections r) {
    return r == CarReflections::PerPixel ? "pixel" : r == CarReflections::PerTriangle ? "triangle" : "auto";
}

std::optional<CarReflections> parse_car_reflections(std::string_view word) {
    while (!word.empty() && std::isspace(static_cast<unsigned char>(word.front()))) word.remove_prefix(1);
    while (!word.empty() && std::isspace(static_cast<unsigned char>(word.back()))) word.remove_suffix(1);
    for (CarReflections r : {CarReflections::Automatic, CarReflections::PerPixel, CarReflections::PerTriangle}) {
        const std::string_view w = car_reflections_word(r);
        if (w.size() != word.size()) continue;
        bool same = true;
        for (size_t i = 0; i < w.size() && same; ++i) same = std::tolower(static_cast<unsigned char>(word[i])) == w[i];
        if (same) return r;
    }
    return std::nullopt;
}

bool wants_per_pixel(CarReflections r, bool mobile) {
    return r == CarReflections::PerPixel || (r == CarReflections::Automatic && !mobile);
}

ReflectionsNow reflections_now(CarReflections r, bool mobile, bool stencil, bool stencil_supported) {
    if (!wants_per_pixel(r, mobile)) return ReflectionsNow::PerTriangle;
    if (stencil) return ReflectionsNow::PerPixel;
    return stencil_supported ? ReflectionsNow::PerPixelAfterRestart : ReflectionsNow::PerTriangle;
}

std::vector<std::string> car_reflections_choices(bool mobile, bool stencil, bool stencil_supported) {
    const ReflectionsNow a = reflections_now(CarReflections::Automatic, mobile, stencil, stencil_supported);
    return {a == ReflectionsNow::PerPixel               ? "Automatic (per pixel)"
            : a == ReflectionsNow::PerPixelAfterRestart ? "Automatic (per pixel after a restart)"
                                                        : "Automatic (per triangle)",
            "Per pixel", "Per triangle"};
}

std::string car_reflections_note(CarReflections r, bool mobile, bool stencil, bool stencil_supported) {
    if (r != CarReflections::PerPixel) return {};
    switch (reflections_now(r, mobile, stencil, stencil_supported)) {
    case ReflectionsNow::PerTriangle: return "drawn per triangle: this GPU has no stencil";
    case ReflectionsNow::PerPixelAfterRestart: return "takes effect after a restart";
    default: return {};
    }
}

} // namespace gt3r::render
