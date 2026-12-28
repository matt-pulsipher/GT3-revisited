// The course the menus build ahead of the race (race/course_ahead.h): what the race's load may take, and what is let go
// of when the disc closes. The work is given, so no GPU or disc is needed.

#include "test_framework.h"

#include "race/course_ahead.h"
#include "vfs/vfs.h"

#include <atomic>
#include <chrono>
#include <memory>
#include <thread>

using namespace gt3r;
using namespace gt3r::race;

namespace {

int g_disc_a, g_disc_b; // (only their addresses are used, as two discs' Vfs)
const Vfs* disc_a() { return reinterpret_cast<const Vfs*>(&g_disc_a); }
const Vfs* disc_b() { return reinterpret_cast<const Vfs*>(&g_disc_b); }

std::atomic<int> g_made{0}; // how many works ran

std::function<std::unique_ptr<CourseAhead>()> made(const char* bytes) {
    return [bytes] {
        ++g_made;
        auto c = std::make_unique<CourseAhead>();
        c->file = std::make_shared<const Bytes>(Bytes(bytes, bytes + 4));
        return c;
    };
}

} // namespace

TEST(course_ahead_taken_by_the_race_it_was_built_for) {
    forget_course_ahead();
    g_made = 0;
    CHECK(take_course_ahead(disc_a(), "courses/trialmt", "trialmt", true) == nullptr); // none started
    start_course_ahead(disc_a(), "courses/trialmt", "trialmt", true, made("TMTN"));
    start_course_ahead(disc_a(), "courses/laguna", "laguna", true, made("LGNA")); // one is under way: this is not started
    std::unique_ptr<CourseAhead> c = take_course_ahead(disc_a(), "courses/trialmt", "trialmt", true);
    CHECK(c && c->file && (*c->file)[0] == 'T');
    CHECK(g_made == 1); // the second one never ran
    CHECK(take_course_ahead(disc_a(), "courses/trialmt", "trialmt", true) == nullptr); // taken once
}

TEST(course_ahead_for_something_else_is_let_go) {
    forget_course_ahead();
    const struct {
        const Vfs* vfs;
        const char *path, *label;
        bool sheen;
    } others[] = {{disc_b(), "courses/trialmt", "trialmt", true},  // another disc
                  {disc_a(), "courses/laguna", "trialmt", true},   // another course file
                  {disc_a(), "courses/trialmt", "laguna", true},   // another course name
                  {disc_a(), "courses/trialmt", "trialmt", false}}; // other options
    for (const auto& o : others) {
        start_course_ahead(disc_a(), "courses/trialmt", "trialmt", true, made("TMTN"));
        CHECK(take_course_ahead(o.vfs, o.path, o.label, o.sheen) == nullptr);
        CHECK(take_course_ahead(disc_a(), "courses/trialmt", "trialmt", true) == nullptr); // and gone
    }
}

TEST(course_ahead_gone_when_the_disc_closes) {
    forget_course_ahead();
    std::atomic<bool> finished{false};
    start_course_ahead(disc_a(), "courses/trialmt", "trialmt", true, [&finished] {
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
        finished = true;
        return std::make_unique<CourseAhead>();
    });
    forget_course_ahead();
    CHECK(finished); // the thread is over: nothing reads the disc or the GPU afterwards
    CHECK(take_course_ahead(disc_a(), "courses/trialmt", "trialmt", true) == nullptr);
    start_course_ahead(disc_a(), "courses/trialmt", "trialmt", true, made("TMTN")); // and the next one can start
    CHECK(take_course_ahead(disc_a(), "courses/trialmt", "trialmt", true) != nullptr);
}
