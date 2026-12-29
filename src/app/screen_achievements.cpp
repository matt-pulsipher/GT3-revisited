#include "app/app.h"

#include "app/achievements_ui.h"
#include "app/screen_registry.h"

namespace gt3r {
namespace {

class AchievementsScreen final : public Screen {
public:
    bool landscape_ui() const override { return true; }
    bool menu_input_any_device() const override { return true; }
    bool clickable(float x, float y) const override { return page_.clickable(x, y); }
    void cancel_contact() override { pointer_.clear(); page_.cancel(); }
    void on_event(App&, const SDL_Event& e) override {
        pointer_.event(e, true);
        page_.event(e);
    }
    void update(App& app, double dt) override {
        if (page_.update(app.achievements, app.window(), app.menu(), pointer_.take(), dt, app.touch_ui()))
            app.pop();
    }
    void render(App& app, Ui& ui) override { page_.render(app.achievements, ui); }

private:
    PointerInput pointer_;
    gt3r::ra::Page page_;
};

} // namespace

std::unique_ptr<Screen> make_achievements_screen() { return std::make_unique<AchievementsScreen>(); }

GT3R_REGISTER_PLAYER_SCREEN_NO_DISC(achievements, "achievements", "RetroAchievements",
                                    "Sign in and view Casual Mode progress for this disc.", 12,
                                    [] { return make_achievements_screen(); });

} // namespace gt3r
