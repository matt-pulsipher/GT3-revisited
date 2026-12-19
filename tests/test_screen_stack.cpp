// Screen stack changes (base/screen_stack.h): applied in order, each one a recent event naming
// the screens. No game data.

#include "test_framework.h"

#include "base/screen_stack.h"

#include <memory>
#include <string>
#include <vector>

using namespace gt3r;

namespace {

struct TestScreen {
    virtual ~TestScreen() = default;
};
struct HomeScreen : TestScreen {};
struct OptionsScreen : TestScreen {};
struct DriveScreen : TestScreen {};
struct NumberedScreen : TestScreen {
    NumberedScreen(int n, std::vector<int>& gone) : n_(n), gone_(gone) {}
    ~NumberedScreen() override { gone_.push_back(n_); }
    int n_;
    std::vector<int>& gone_;
};

std::vector<std::string> event_lines(const FlightRecorder& fr) {
    std::vector<std::string> out;
    const std::string all = fr.format_all();
    size_t at = 0;
    for (size_t nl; (nl = all.find('\n', at)) != std::string::npos; at = nl + 1) {
        const std::string line = all.substr(at, nl - at);
        if (const size_t tag = line.find("[screen] "); tag != std::string::npos) out.push_back(line.substr(tag + 9));
    }
    return out;
}

} // namespace

TEST(screen_stack_class_name) {
    CHECK(class_name(typeid(HomeScreen)) == "HomeScreen");
    CHECK(class_name(typeid(FlightRecorder)) == "FlightRecorder");
}

TEST(screen_stack_records_each_change) {
    FlightRecorder fr([] { return u64(0); });
    std::vector<std::unique_ptr<TestScreen>> screens, pending;
    int pops = 0;

    pending.push_back(std::make_unique<HomeScreen>());
    apply_screen_changes(screens, pending, pops, fr);
    pending.push_back(std::make_unique<OptionsScreen>());
    apply_screen_changes(screens, pending, pops, fr);
    ++pops;
    apply_screen_changes(screens, pending, pops, fr);
    ++pops;
    pending.push_back(std::make_unique<DriveScreen>());
    apply_screen_changes(screens, pending, pops, fr);
    apply_screen_changes(screens, pending, pops, fr); // nothing to do: nothing recorded
    pops = 3; // more than the stack holds
    apply_screen_changes(screens, pending, pops, fr);

    CHECK(screens.empty() && pending.empty() && pops == 0);
    const std::vector<std::string> lines = event_lines(fr);
    CHECK(lines.size() == 5);
    if (lines.size() != 5) return;
    CHECK(lines[0] == "push HomeScreen [1]");
    CHECK(lines[1] == "push OptionsScreen [2]");
    CHECK(lines[2] == "pop OptionsScreen -> HomeScreen [1]");
    CHECK(lines[3] == "replace HomeScreen -> DriveScreen [1]");
    CHECK(lines[4] == "pop DriveScreen [0]");
}

TEST(screen_stack_clears_from_the_top) {
    std::vector<int> gone;
    std::vector<std::unique_ptr<TestScreen>> screens;
    for (int n = 1; n <= 3; ++n) screens.push_back(std::make_unique<NumberedScreen>(n, gone));
    clear_screens(screens);
    CHECK(screens.empty());
    CHECK(gone == (std::vector<int>{3, 2, 1}));
    clear_screens(screens); // an empty stack stays empty
    CHECK(gone.size() == 3);
}
