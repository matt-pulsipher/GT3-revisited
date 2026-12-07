#include "race/time_of_day.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace gt3r::race {

namespace {

struct Key {
    float hour;
    std::array<float, 3> scenery, sky, car;
    float sun, lamps;
};

// The day's keys, hour order; the look between two keys is a smooth blend, and the day wraps.
// The colours multiply what the course draws: 1 is the course as GT3 has it (a day course is
// lit for about midday), below 1 darker, the balance of the three the light's colour.
constexpr Key kKeys[] = {
    // hour   scenery                 sky                     car                    sun   lamps
    {0.0f, {0.27f, 0.30f, 0.43f}, {0.07f, 0.08f, 0.18f}, {0.40f, 0.43f, 0.58f}, 0.0f, 1.0f},
    {4.6f, {0.27f, 0.30f, 0.43f}, {0.07f, 0.08f, 0.18f}, {0.40f, 0.43f, 0.58f}, 0.0f, 1.0f},
    {5.6f, {0.40f, 0.38f, 0.52f}, {0.32f, 0.28f, 0.44f}, {0.48f, 0.47f, 0.60f}, 0.0f, 1.0f},
    {6.5f, {0.82f, 0.68f, 0.60f}, {1.00f, 0.70f, 0.56f}, {0.88f, 0.74f, 0.66f}, 0.6f, 0.3f},
    {8.0f, {1.00f, 0.96f, 0.92f}, {1.00f, 0.96f, 0.94f}, {1.00f, 0.97f, 0.93f}, 1.0f, 0.0f},
    {10.0f, {1.00f, 1.00f, 1.00f}, {1.00f, 1.00f, 1.00f}, {1.00f, 1.00f, 1.00f}, 1.0f, 0.0f},
    {15.5f, {1.00f, 1.00f, 1.00f}, {1.00f, 1.00f, 1.00f}, {1.00f, 1.00f, 1.00f}, 1.0f, 0.0f},
    {17.5f, {1.00f, 0.86f, 0.68f}, {1.00f, 0.80f, 0.60f}, {1.00f, 0.88f, 0.72f}, 1.0f, 0.0f},
    {18.7f, {0.86f, 0.58f, 0.44f}, {1.00f, 0.56f, 0.40f}, {0.90f, 0.66f, 0.52f}, 0.7f, 0.4f},
    {19.5f, {0.52f, 0.42f, 0.48f}, {0.50f, 0.32f, 0.40f}, {0.60f, 0.52f, 0.58f}, 0.0f, 0.9f},
    {20.4f, {0.32f, 0.32f, 0.47f}, {0.12f, 0.13f, 0.28f}, {0.44f, 0.45f, 0.60f}, 0.0f, 1.0f},
    {21.5f, {0.27f, 0.30f, 0.43f}, {0.07f, 0.08f, 0.18f}, {0.40f, 0.43f, 0.58f}, 0.0f, 1.0f},
    {24.0f, {0.27f, 0.30f, 0.43f}, {0.07f, 0.08f, 0.18f}, {0.40f, 0.43f, 0.58f}, 0.0f, 1.0f},
};

struct NamedTime {
    const char* name;
    const char* key;
    float hour;
};
constexpr NamedTime kNamedTimes[TimeOfDay::kTimes] = {
    {"Track", "track", -1.0f},  {"Dawn", "dawn", 6.2f},      {"Morning", "morning", 9.0f},
    {"Midday", "midday", 12.0f}, {"Evening", "evening", 17.3f}, {"Sunset", "sunset", 18.7f},
    {"Dusk", "dusk", 19.6f},     {"Twilight", "twilight", 20.3f}, {"Night", "night", 23.0f},
};

constexpr int kSpeedValues[TimeOfDay::kSpeeds] = {0, 10, 30, 60, 120, 240, 480};

float smooth(float t) { return t * t * (3.0f - 2.0f * t); }

} // namespace

float TodLook::car_brightness() const { return 0.2126f * car[0] + 0.7152f * car[1] + 0.0722f * car[2]; }

const char* TimeOfDay::time_name(int i) { return kNamedTimes[std::clamp(i, 0, kTimes - 1)].name; }
const char* TimeOfDay::time_key(int i) { return kNamedTimes[std::clamp(i, 0, kTimes - 1)].key; }
float TimeOfDay::time_hour(int i) { return kNamedTimes[std::clamp(i, 0, kTimes - 1)].hour; }

int TimeOfDay::time_index(const std::string& key) {
    for (int i = 0; i < kTimes; ++i)
        if (key == kNamedTimes[i].key) return i;
    return 0;
}

int TimeOfDay::speed_value(int i) { return kSpeedValues[std::clamp(i, 0, kSpeeds - 1)]; }

int TimeOfDay::speed_index(int value) {
    int best = 0;
    for (int i = 1; i < kSpeeds; ++i)
        if (std::abs(kSpeedValues[i] - value) < std::abs(kSpeedValues[best] - value)) best = i;
    return best;
}

std::string TimeOfDay::speed_name(int i) {
    const int v = speed_value(i);
    if (v == 0) return "Off";
    // One race minute is v minutes of the day.
    if (v % 60 == 0) return "1 min = " + std::to_string(v / 60) + (v == 60 ? " hour" : " hours");
    return "1 min = " + std::to_string(v) + " min";
}

void TimeOfDay::configure(float start_hour, float speed) {
    speed_ = std::max(speed, 0.0f);
    active_ = start_hour >= 0 || speed_ > 0;
    start_ = start_hour >= 0 ? std::fmod(start_hour, 24.0f) : 12.0f;
}

float TimeOfDay::hour(double race_seconds) const {
    const double h = double(start_) + double(speed_) * std::max(race_seconds, 0.0) / 3600.0;
    return float(std::fmod(h, 24.0));
}

TodLook TimeOfDay::at(float hour) {
    hour = std::fmod(std::fmod(hour, 24.0f) + 24.0f, 24.0f);
    const Key* a = &kKeys[0];
    const Key* b = &kKeys[1];
    for (size_t i = 0; i + 1 < std::size(kKeys); ++i)
        if (hour >= kKeys[i].hour && hour <= kKeys[i + 1].hour) {
            a = &kKeys[i], b = &kKeys[i + 1];
            break;
        }
    const float span = b->hour - a->hour;
    const float t = span > 0 ? smooth((hour - a->hour) / span) : 0.0f;
    auto mix = [t](float x, float y) { return x + (y - x) * t; };
    TodLook l;
    for (size_t c = 0; c < 3; ++c) {
        l.scenery[c] = mix(a->scenery[c], b->scenery[c]);
        l.sky[c] = mix(a->sky[c], b->sky[c]);
        l.car[c] = mix(a->car[c], b->car[c]);
    }
    l.sun = mix(a->sun, b->sun);
    l.lamps = mix(a->lamps, b->lamps);
    return l;
}

} // namespace gt3r::race
