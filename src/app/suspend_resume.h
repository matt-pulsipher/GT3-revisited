#pragma once

// Resuming a suspended race, from its page on Home (screen_suspended.cpp) and from the question the game's menus ask before
// something that would end it (SuspendPrompt, screen_gt3menu.cpp).

#include "app/suspend_ux.h"
#include "app/ui.h"
#include "race/suspend_saves.h"

#include <functional>
#include <optional>
#include <string>

namespace gt3r {

class App;
namespace menu::flow {
struct GameRequest;
}

namespace suspend_ux {

race::suspend::SuspendSaves suspend_saves(App& app); // the open disc's

// Whether the game it belongs to is still the one saved now (race::suspend::career_unchanged).
bool resumable(App& app, const race::suspend::SuspendedRun& run);

// Starts the race again, its screen pushed on top. `menus` puts the game's menus under it, ready for its result (not called
// for a Quick race). Returns "" or why it could not be resumed; nothing has changed then.
std::string resume_run(App& app, const race::suspend::SuspendedRun& run,
                       const std::function<void(const menu::flow::GameRequest&)>& menus);

} // namespace suspend_ux

// "You have a suspended race": a dialog over the game's menus.
class SuspendPrompt {
public:
    enum class Choice { None, Resume, GoOn, Back };
    // `go_on`: what the player was about to do, as its button says it ("Open GT Mode"); `warning`: what that does to the race.
    void open(race::suspend::SuspendedRun run, std::string go_on, std::string warning);
    void close() { run_.reset(); }
    bool is_open() const { return run_.has_value(); }
    const race::suspend::SuspendedRun& run() const { return *run_; }
    void set_message(std::string m) { message_ = std::move(m); } // in place of the warning
    void event(const SDL_Event& e) { pointer_.event(e); }
    bool clickable(float x, float y) const { return hits_.at(x, y) != nullptr; }
    Choice update(App& app);
    void render(Ui& ui);

private:
    std::optional<race::suspend::SuspendedRun> run_;
    std::string go_on_, warning_, message_;
    int focus_ = 0;
    bool released_ = false; // the press that opened it has been let go
    PointerInput pointer_;
    HitList hits_;
};

} // namespace gt3r
