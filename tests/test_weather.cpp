// A mod course's weather (formats/course/course_weather.h, race/weather.h): the [weather] keys and their refusals, the
// lightning's schedule from a seed (the same flashes every run and in its replay), the weather overlay, the level
// [video] weather_effects gives, and the sounds made for it.

#include "test_framework.h"

#include "formats/course/course_weather.h"
#include "race/weather.h"
#include "render/video_settings.h"

#include <cmath>

using namespace gt3r;

namespace {

bool refused(std::string_view ini) {
    try {
        course::course_weather(IniDocument::parse(ini));
    } catch (const FormatError&) {
        return true;
    }
    return false;
}

} // namespace

TEST(weather_keys) {
    using course::CourseWeather;
    CHECK(!course::course_weather(IniDocument::parse("[course]\nname = Dry\n")).any());
    CHECK(course::course_weather(IniDocument::parse("[weather]\nrain = heavy\nlightning = on\ndarkness = 0.3\n")) ==
          (CourseWeather{1.0f, true, 0.3f}));
    CHECK(course::course_weather(IniDocument::parse("[weather]\nrain = Light\n")) == (CourseWeather{0.35f, false, 0.0f}));
    CHECK(course::course_weather(IniDocument::parse("[weather]\nrain = 0.6\nlightning = off\n")) == (CourseWeather{0.6f, false, 0.0f}));
    CHECK(!course::course_weather(IniDocument::parse("[weather]\nrain = off\n")).any());
    CHECK(course::course_weather(IniDocument::parse("[weather]\ndarkness = 1\n")).any());
    // Refused: words and numbers out of range, a key [weather] does not have.
    CHECK(refused("[weather]\nrain = buckets\n"));
    CHECK(refused("[weather]\nrain = 1.5\n"));
    CHECK(refused("[weather]\nrain = -0.1\n"));
    CHECK(refused("[weather]\nlightning = sometimes\n"));
    CHECK(refused("[weather]\ndarkness = dark\n"));
    CHECK(refused("[weather]\ndarkness = 0.5x\n"));
    CHECK(refused("[weather]\nfog = thick\n"));
}

// The strikes are the seed's alone: the same times and flashes on every run (the run's clock is the replay's), others
// for another course.
TEST(weather_lightning_schedule) {
    const u32 seed = race::weather_seed("trialstorm");
    CHECK(seed == race::weather_seed("trialstorm") && seed != race::weather_seed("trialmt"));
    race::LightningSchedule a(seed), b(seed), c(race::weather_seed("trialmt"));
    // b is asked in another order (its later strikes first): the same strikes.
    const race::LightningStrike late = b.strike(20);
    CHECK(late.t == a.strike(20).t && late.strength == a.strike(20).strength);
    CHECK(a.strike(0).t != c.strike(0).t);
    CHECK(a.strike(0).t >= 4.0 && a.strike(0).t <= 10.0);
    for (size_t k = 1; k < 40; ++k) {
        const double gap = a.strike(k).t - a.strike(k - 1).t;
        CHECK(gap >= 8.0 && gap <= 22.0);
        const race::LightningStrike& s = a.strike(k);
        CHECK(s.strength >= 0.55f && s.strength <= 1.0f && s.pulses >= 1 && s.pulses <= 3);
        CHECK(s.thunder >= 1.0f && s.thunder <= 6.0f);
    }
    // The flash: dark before the first strike and between strikes, its strength 20 ms into a strike.
    CHECK(a.flash(0) == 0 && a.flash(a.strike(0).t - 0.01) == 0);
    CHECK(std::fabs(a.flash(a.strike(0).t + 0.02) - a.strike(0).strength) < 1e-4f);
    CHECK(a.flash(a.strike(0).t + 3.0) < 1e-3f);
    for (double t = 0; t < 120; t += 0.37) CHECK(a.flash(t) == b.flash(t));
    // Every thunder heard once over any cut of the clock into frames.
    std::vector<size_t> heard;
    for (double t = 0; t < 200; t += 1.0 / 60) {
        const std::vector<size_t> k = a.thunder_between(t, t + 1.0 / 60);
        heard.insert(heard.end(), k.begin(), k.end());
    }
    CHECK(!heard.empty());
    for (size_t i = 0; i < heard.size(); ++i) CHECK(heard[i] == i);
    CHECK(a.strike(heard.size() - 1).t + a.strike(heard.size() - 1).thunder <= 200 + 1.0 / 60);
    CHECK(a.strike(heard.size()).t + a.strike(heard.size()).thunder > 200);
}

// The overlay: nothing without darkness or a flash; a black layer, then the flash added.
TEST(weather_overlay) {
    render::ScreenBatch b;
    b.rect = {0, 0, 640, 360};
    race::add_weather_overlay(b, 0, 0);
    CHECK(b.empty());
    race::add_weather_overlay(b, 0.3f, 0);
    CHECK(b.draws.size() == 1 && b.draws[0].blend == render::BlendMode::Alpha && std::fabs(b.verts[0].rgba[3] - 0.3f) < 1e-6f);
    b.clear();
    race::add_weather_overlay(b, 0.3f, 1.0f);
    CHECK(b.draws.size() == 2 && b.draws[1].blend == render::BlendMode::Additive && b.verts.size() == 12);
    CHECK(b.verts[0].rgba[3] < 0.3f);                                                // (the flash lifts the darkness)
    CHECK(b.verts[4].rgba[3] > b.verts[7].rgba[3] && b.verts[8].rgba[3] > b.verts[11].rgba[3]); // (strongest at the top)
}

TEST(weather_effects_setting) {
    using render::WeatherEffects;
    CHECK(render::weather_effects_setting(IniDocument{}) == WeatherEffects::Automatic);
    CHECK(render::weather_effects_level(WeatherEffects::Automatic, false) == WeatherEffects::Full);
    CHECK(render::weather_effects_level(WeatherEffects::Automatic, true) == WeatherEffects::Reduced);
    CHECK(render::weather_effects_level(WeatherEffects::Off, false) == WeatherEffects::Off);
    CHECK(render::weather_effects_level(WeatherEffects::Full, true) == WeatherEffects::Full);
    CHECK(render::weather_effects_setting(IniDocument::parse("[video]\nweather_effects = OFF\n")) == WeatherEffects::Off);
    CHECK(render::weather_effects_setting(IniDocument::parse("[video]\nweather_effects = loud\n")) == WeatherEffects::Automatic);
    for (WeatherEffects w : {WeatherEffects::Automatic, WeatherEffects::Full, WeatherEffects::Reduced, WeatherEffects::Off}) {
        IniDocument c;
        c.set("video", "weather_effects", render::weather_effects_word(w));
        CHECK(render::weather_effects_setting(c) == w);
    }
}

// The sounds: a two-second rain loop and a five-second peal of thunder, neither silent nor clipped, the same each time.
TEST(weather_sounds) {
    const std::vector<s16> rain = race::WeatherSound::rain_pcm(), thunder = race::WeatherSound::thunder_pcm();
    CHECK(rain.size() == 28 + 44100 && thunder.size() == 22050 * 5);
    CHECK(rain == race::WeatherSound::rain_pcm());
    auto rms = [](const std::vector<s16>& v, size_t from, size_t to) {
        double s = 0;
        for (size_t i = from; i < to; ++i) s += double(v[i]) * v[i];
        return std::sqrt(s / double(to - from));
    };
    CHECK(rms(rain, 28, rain.size()) > 2000);
    CHECK(rms(thunder, 0, 22050 * 2) > 2000);
    CHECK(rms(thunder, 22050 * 4 + 22000, thunder.size()) < rms(thunder, 0, 22050 * 2) / 20); // (dies away)
    race::WeatherSound s;
    s.load(course::CourseWeather{});
    CHECK(!s.loaded());
    s.load(course::CourseWeather{0.0f, true, 0.0f});
    CHECK(s.loaded());
}
