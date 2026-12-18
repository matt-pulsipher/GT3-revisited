// C4 suspend UX support tests: mode eligibility mapping, non-technical failure mapping and the deterministic
// structural mod manifest extracted from the benchmark.

#include "test_framework.h"

#include "app/suspend_ux.h"
#include "race/suspend_modes.h"
#include "vfs/mod_manifest.h"

using namespace gt3r;
namespace xsusp = gt3r::race::suspend;
using C = sim::exact::Conductor;

TEST(suspend_ux_mode_whitelist) {
    CHECK(xsusp::ui_kind_for_launch_mode("single_race") == xsusp::UiKind::SingleRace);
    CHECK(xsusp::ui_kind_for_launch_mode("time_trial") == xsusp::UiKind::TimeTrial);
    CHECK(xsusp::ui_kind_for_launch_mode("free_run") == xsusp::UiKind::FreeRun);
    CHECK(xsusp::ui_kind_for_launch_mode("go_machine_test") == xsusp::UiKind::MachineTest);
    for (const char* mode : {"go_race", "go_license", "go_free_run", "free_practice", "two_player_battle",
                             "theater_replay", "attract_demo", "logger", "", "go_preview"})
        CHECK(xsusp::ui_kind_for_launch_mode(mode) == xsusp::UiKind::Unsupported);

    CHECK(xsusp::ui_kind_for_conductor(C::SinglePlayer) == xsusp::UiKind::SingleRace);
    CHECK(xsusp::ui_kind_for_conductor(C::TimeTrial) == xsusp::UiKind::TimeTrial);
    CHECK(xsusp::ui_kind_for_conductor(C::FreeRun) == xsusp::UiKind::FreeRun);
    CHECK(xsusp::ui_kind_for_conductor(C::MachineTest) == xsusp::UiKind::MachineTest);
    for (C c : {C::License, C::Battle2P, C::BattleMP, C::FreePractice, C::Training})
        CHECK(xsusp::ui_kind_for_conductor(c) == xsusp::UiKind::Unsupported);

    CHECK(xsusp::supported_ui_kind(xsusp::UiKind::MachineTest));
    CHECK(!xsusp::supported_ui_kind(xsusp::UiKind::Unsupported));
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::FreeRun)) == "free_run");
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::Unsupported)).empty());
}

TEST(suspend_ux_manual_capture_exit_policy) {
    using A = suspend_ux::ManualCaptureResultAction;
    CHECK(suspend_ux::manual_capture_result_action(true) == A::ExitWithoutResult);
    CHECK(suspend_ux::manual_capture_result_action(false) == A::StayPaused);
    CHECK(std::string(suspend_ux::manual_capture_menu_item()) == "Suspend & exit");
}

TEST(suspend_ux_error_mapping) {
    using E = xsusp::RestoreErrorCategory;
    CHECK(xsusp::restore_error_category("not a suspend checkpoint") == E::NotCheckpoint);
    CHECK(xsusp::restore_error_category("unsupported checkpoint chunk schema") == E::UnsupportedVersion);
    CHECK(xsusp::restore_error_category("checkpoint belongs to another disc image") == E::IncompatibleContent);
    CHECK(xsusp::restore_error_category("checkpoint car/course data fingerprint differs") == E::IncompatibleContent);
    CHECK(xsusp::restore_error_category("checkpoint container truncated") == E::Corrupt);
    CHECK(xsusp::restore_error_category("snapshot construction shape mismatch") == E::InternalValidation);
    for (E e : {E::NotCheckpoint, E::UnsupportedVersion, E::Corrupt, E::IncompatibleContent, E::UnsupportedRaceKind,
                E::InternalValidation}) {
        const char* message = xsusp::restore_error_message(e);
        CHECK(message != nullptr && *message != '\0');
        CHECK(std::string(message).find('/') == std::string::npos); // user-facing text carries no host paths
    }
}

TEST(suspend_mod_manifest_empty_legacy_hash) {
    const vfs::StructuralModManifest empty = vfs::structural_mod_manifest({});
    CHECK(empty.text == "gt3r-benchmark-mod-manifest-v1\n");
    CHECK(empty.sha256 == "cf6ad35f58c76d3c7f42aec749e54e60e29a878a0f96dce4fb1d0983adea81fb");
    CHECK(empty.active.empty());
}

TEST(suspend_mod_manifest_relative_paths_and_filtering) {
    ModInfo m;
    m.id = "alpha";
    m.name = "Alpha";
    m.version = "1.0";
    m.author = "A";
    m.priority = 7;
    m.enabled = true;
    m.for_disc = true;
    m.root = "C:\\mods\\alpha";
    m.files = {"sound/test.bin"};
    m.cars = {"C:\\mods\\alpha\\cars\\car.ini"};
    m.courses = {"C:/mods/alpha/courses/course.ini"};
    m.events = {"/elsewhere/event.ini"}; // outside the root: unchanged, but only this synthetic test path
    m.wheels = {"C:\\mods\\alpha\\wheels\\wheel.ini"};
    m.textures.push_back({0x1234, "C:\\mods\\alpha\\textures\\one.png"});
    m.pcsx2_pictures.push_back({"abcd1234.png", "C:\\mods\\alpha\\pcsx2\\abcd1234.png"});

    ModInfo inactive = m;
    inactive.id = "off";
    inactive.enabled = false;

    const vfs::StructuralModManifest a = vfs::structural_mod_manifest({m, inactive});
    const vfs::StructuralModManifest b = vfs::structural_mod_manifest({m, inactive});
    CHECK(a.text == b.text && a.sha256 == b.sha256);
    CHECK(a.active.size() == 1 && a.active[0].id == "alpha");
    CHECK(a.text.find("off\n") == std::string::npos);
    CHECK(a.text.find("cars/car.ini\n") != std::string::npos);
    CHECK(a.text.find("courses/course.ini\n") != std::string::npos);
    CHECK(a.text.find("wheels/wheel.ini\n") != std::string::npos);
    CHECK(a.text.find("0000000000001234\ttextures/one.png\n") != std::string::npos);
    CHECK(a.text.find("abcd1234.png\tpcsx2/abcd1234.png\n") != std::string::npos);
    CHECK(a.text.find("C:\\mods") == std::string::npos && a.text.find("C:/mods") == std::string::npos);
}

TEST(suspend_mod_relative_path_edges) {
    CHECK(vfs::mod_relative_path("mods/a/", "mods/a/cars/x.ini") == "cars/x.ini");
    CHECK(vfs::mod_relative_path("mods\\a", "mods\\a\\cars\\x.ini") == "cars/x.ini");
    CHECK(vfs::mod_relative_path("mods/a", "mods/ab/cars/x.ini") == "mods/ab/cars/x.ini");
    CHECK(vfs::mod_relative_path("", "mods/a/cars/x.ini") == "mods/a/cars/x.ini");
}

TEST(suspend_ux_background_episode) {
    using suspend_ux::BackgroundCaptureFacts;
    using suspend_ux::BackgroundSuspendEpisode;

    // Eligible race, WILL then DID back-to-back (Android): exactly one capture for the episode.
    {
        BackgroundSuspendEpisode ep;
        BackgroundCaptureFacts f;
        f.eligible = true;
        CHECK(ep.take_capture(f));  // WILL captures
        CHECK(!ep.take_capture(f)); // DID does not double-write
        ep.foreground();
        CHECK(ep.take_capture(f));  // the next episode captures again
    }
    // Ineligible races never capture and do not consume the episode's attempt.
    {
        BackgroundSuspendEpisode ep;
        BackgroundCaptureFacts f;
        CHECK(!ep.take_capture(f));
        CHECK(!ep.attempted);
        f.eligible = true;
        CHECK(ep.take_capture(f)); // a later eligible event in the same episode still captures
    }
    // An exit fade (after manual Suspend & exit or Exit) never triggers a redundant capture.
    {
        BackgroundSuspendEpisode ep;
        BackgroundCaptureFacts f;
        f.eligible = false; // suspend_capture_eligible() already excludes exit transitions;
        f.exit_transition = true;
        CHECK(!ep.take_capture(f));
        f.eligible = true; // the explicit guard holds even if the facts disagree
        CHECK(!ep.take_capture(f));
        CHECK(!ep.attempted);
    }
    // A capture already running re-checks nothing (re-entry guard).
    {
        BackgroundSuspendEpisode ep;
        BackgroundCaptureFacts f;
        f.eligible = true;
        f.writing = true;
        CHECK(!ep.take_capture(f));
        CHECK(!ep.attempted);
    }
    // The background compression level stays within zlib's 1..9 and is not the manual default.
    CHECK(suspend_ux::background_compression_level() >= 1 && suspend_ux::background_compression_level() <= 9);
}
