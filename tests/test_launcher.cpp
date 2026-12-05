// A launcher that installs the game (platform/launcher.h): RECOMPLAUNCHER=1 is read as started by
// it, RECOMPLAUNCHER_DATA is the user data folder after GT3R_DATA_DIR and before portable.ini and
// the per-user folder (game::user_data_dir), and caches go in its "cache" folder.

#include "test_framework.h"

#include "game/gt_save.h"
#include "platform/launcher.h"

#include <SDL3/SDL_stdinc.h>

#include <optional>
#include <string>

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
