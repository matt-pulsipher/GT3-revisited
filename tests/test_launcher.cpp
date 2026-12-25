// A launcher that installs the game (platform/launcher.h): RECOMPLAUNCHER=1 is read as started by
// it, RECOMPLAUNCHER_DATA is the user data folder after GT3R_DATA_DIR and before portable.ini and
// the per-user folder (game::user_data_dir), and caches go in its "cache" folder.

#include "test_framework.h"

#include "base/config.h"
#include "base/file.h"
#include "formats/json.h"
#include "game/gt_save.h"
#include "platform/launcher.h"
#include "race/cinema_scene.h"
#include "render/device_test.h"
#include "render/video_settings.h"

#include <SDL3/SDL_stdinc.h>

#include <optional>
#include <set>
#include <string>
#include <string_view>

using namespace gt3r;

namespace {

// Sets (or with nullopt unsets) a variable in SDL's environment, as SDL_getenv reads it, and puts
// back its old value when it goes out of scope.
class ScopedEnv {
public:
    ScopedEnv(const char* name, std::optional<std::string> value) : name_(name) {
        if (const char* old = SDL_getenv(name)) old_ = old;
        put(value);
    }
    ~ScopedEnv() { put(old_); }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;

private:
    void put(const std::optional<std::string>& v) {
        if (v) SDL_SetEnvironmentVariable(SDL_GetEnvironment(), name_, v->c_str(), true);
        else SDL_UnsetEnvironmentVariable(SDL_GetEnvironment(), name_);
    }
    const char* name_;
    std::optional<std::string> old_;
};

} // namespace

TEST(launcher_installed_only_for_one) {
    CHECK(platform::launcher_installed("1"));
    CHECK(!platform::launcher_installed(nullptr));
    CHECK(!platform::launcher_installed(""));
    CHECK(!platform::launcher_installed("0"));
    CHECK(!platform::launcher_installed("true"));
}

TEST(launcher_data_dir_trailing_separator) {
    CHECK(platform::launcher_data_dir(nullptr).empty());
    CHECK(platform::launcher_data_dir("").empty());
    CHECK(platform::launcher_data_dir("/games/gt3r/recompdata") == "/games/gt3r/recompdata/");
    CHECK(platform::launcher_data_dir("/games/gt3r/recompdata/") == "/games/gt3r/recompdata/");
    CHECK(platform::launcher_data_dir("C:\\Games\\GT3R\\recompdata\\") == "C:\\Games\\GT3R\\recompdata\\");
}

TEST(launcher_cache_dir) {
    CHECK(platform::cache_dir("/data/", nullptr) == "/data/"); // where the cache always was
    CHECK(platform::cache_dir("/data/", "") == "/data/");
    CHECK(platform::cache_dir("/games/gt3r/recompdata/", "/games/gt3r/recompdata") == "/games/gt3r/recompdata/cache/");
}

TEST(launcher_user_data_dir_order) {
    const std::string launcher = test::temp_dir("launcher-data").string();
    const std::string expect = platform::launcher_data_dir(launcher.c_str());
    {
        // GT3R_DATA_DIR (the run's own folder, test_main.cpp) stays first.
        ScopedEnv data("RECOMPLAUNCHER_DATA", launcher);
        CHECK(SDL_getenv("GT3R_DATA_DIR") != nullptr);
        CHECK(game::user_data_dir() != expect);
        {
            ScopedEnv dev("GT3R_DATA_DIR", std::nullopt);
            CHECK(game::user_data_dir() == expect);
        }
        ScopedEnv dev_empty("GT3R_DATA_DIR", std::string());
        CHECK(game::user_data_dir() == expect); // empty: not set
    }
}

// The launcher's page of settings (recomplauncher.json) and the game read the same config.ini: each choice writes a value the
// game tells apart from the others, and what the page shows for a key not written yet is the game's own default. The launcher
// cannot take a key out again, so a setting the performance benchmark chooses starts at, and can go back to, "auto".
TEST(launcher_settings_page) {
    const std::optional<Bytes> text = read_host_file(std::string(GT3R_SOURCE_DIR) + "/recomplauncher.json");
    CHECK(text.has_value());
    if (!text) return;
    using json::Value;
    const Value page = Value::parse(std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
    CHECK(page["config"].size() == 1);
    const Value& file = page["config"][size_t(0)];
    CHECK(file["format"].string() == "ini");
    CHECK(file["file"][size_t(0)]["path"].string() == "{data}/config.ini");
    for (const char* written : {"ensure", "always", "new"}) CHECK(!file.has(written)); // (only what the player picks)
    CHECK(page["settings"].size() > 0);
    std::set<std::string> benchmarks = {"msaa", "car_detail", "car_reflections", "lighting_shading", "ray_tracing"};
    const auto drawn = [](const IniDocument& ini) { // (what the display line leaves out, added)
        return render::describe_video_settings(ini, false) + ", ray_tracing " + std::to_string(int(race::RenderingPasses::load(ini).ray_tracing)) +
               (to_lower(ini.get("video", "show_fps").value_or("off")) == "on" ? ", fps shown" : "");
    };
    const auto with = [](const std::string& key, const std::string& value) {
        IniDocument ini;
        ini.set("video", key, value);
        return ini;
    };
    for (const Value& setting : page["settings"].items()) {
        CHECK(setting["defaults"].size() == 1);
        if (setting["defaults"].size() != 1) continue;
        const std::string name = setting["defaults"].members().begin()->first, fallback = setting["defaults"].members().begin()->second.string();
        CHECK(name.starts_with("video/"));
        const std::string key = name.substr(name.find('/') + 1);
        CHECK(drawn(with(key, fallback)) == drawn(IniDocument{}));
        if (benchmarks.erase(key)) CHECK(!render::device_test::set_by_hand(with(key, fallback), key));
        bool offered = false;
        std::set<std::string> seen;
        for (const Value& choice : setting["choices"].items()) {
            CHECK(choice["set"].size() == 1 && choice["set"].has(name));
            const std::string& value = choice["set"][name].string();
            offered = offered || value == fallback;
            const IniDocument ini = with(key, value);
            CHECK(seen.insert(drawn(ini) + (render::device_test::set_by_hand(ini, key) ? "" : ", automatic")).second);
        }
        CHECK(offered && seen.size() > 1);
    }
    CHECK(benchmarks.empty());
}
