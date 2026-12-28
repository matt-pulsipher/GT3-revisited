// Suspend support tests: mode eligibility mapping, non-technical failure mapping and the deterministic
// structural mod manifest extracted from the benchmark.

#include "test_framework.h"

#include "app/suspend_ux.h"

#include "base/file.h"
#include "disc/volume.h"
#include "formats/text/charset.h"
#include "game/data/car_database.h"
#include "vfs/vfs.h"
#include "race/suspend_modes.h"
#include "vfs/mod_manifest.h"

using namespace gt3r;
namespace xsusp = gt3r::race::suspend;
using C = sim::exact::Conductor;
namespace xs = sim::exact::suspend;

namespace {

} // namespace

TEST(suspend_ux_mode_whitelist) {
    CHECK(xsusp::ui_kind_for_launch_mode("single_race") == xsusp::UiKind::SingleRace);
    CHECK(xsusp::ui_kind_for_launch_mode("time_trial") == xsusp::UiKind::TimeTrial);
    CHECK(xsusp::ui_kind_for_launch_mode("free_run") == xsusp::UiKind::FreeRun);
    CHECK(xsusp::ui_kind_for_launch_mode("go_machine_test") == xsusp::UiKind::MachineTest);
    CHECK(xsusp::ui_kind_for_launch_mode("go_race") == xsusp::UiKind::GtRace);
    CHECK(xsusp::ui_kind_for_launch_mode("go_license") == xsusp::UiKind::License);
    CHECK(xsusp::ui_kind_for_launch_mode("go_free_run") == xsusp::UiKind::GtFreeRun);
    for (const char* mode : {"free_practice", "two_player_battle", "theater_replay", "attract_demo", "logger", "", "go_preview"})
        CHECK(xsusp::ui_kind_for_launch_mode(mode) == xsusp::UiKind::Unsupported);

    CHECK(xsusp::ui_kind_for_conductor(C::SinglePlayer) == xsusp::UiKind::SingleRace);
    CHECK(xsusp::ui_kind_for_conductor(C::TimeTrial) == xsusp::UiKind::TimeTrial);
    CHECK(xsusp::ui_kind_for_conductor(C::FreeRun) == xsusp::UiKind::FreeRun);
    CHECK(xsusp::ui_kind_for_conductor(C::MachineTest) == xsusp::UiKind::MachineTest);
    CHECK(xsusp::ui_kind_for_conductor(C::License) == xsusp::UiKind::License);
    CHECK(xsusp::ui_kind_for_conductor(C::FreePractice) == xsusp::UiKind::GtRace);
    for (C c : {C::Battle2P, C::BattleMP, C::Training})
        CHECK(xsusp::ui_kind_for_conductor(c) == xsusp::UiKind::Unsupported);

    CHECK(xsusp::supported_ui_kind(xsusp::UiKind::MachineTest));
    CHECK(xsusp::supported_ui_kind(xsusp::UiKind::GtRace));
    CHECK(xsusp::supported_ui_kind(xsusp::UiKind::GtFreeRun));
    CHECK(xsusp::supported_ui_kind(xsusp::UiKind::License));
    CHECK(!xsusp::supported_ui_kind(xsusp::UiKind::Unsupported));
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::FreeRun)) == "free_run");
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::GtRace)) == "go_race");
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::GtFreeRun)) == "go_free_run");
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::License)) == "go_license");
    CHECK(std::string(xsusp::ui_kind_launch_mode(xsusp::UiKind::Unsupported)).empty());
}

TEST(suspend_ux_display_text_is_checkpoint_utf8) {
    CHECK(suspend_ux::suspend_display_text("Midfield", nullptr) == "Midfield");
    // Game text's {0x81, c} escape is ISO-8859-1: the course-style name is valid UTF-8 after conversion.
    const std::string latin = std::string("C\x81\xF4te");
    CHECK(suspend_ux::suspend_display_text(latin, nullptr) == std::string("C\xC3\xB4te"));
    // The R34's V・spec middle dot is EUC-JP bytes A1 A6 in game text and invalid UTF-8 if copied raw.
    // Even without a JIS table the conversion is lossy but structurally valid (U+FFFD), never invalid bytes.
    const std::string game_dot = std::string("V\xA1\xA6spec");
    const std::string display = suspend_ux::suspend_display_text(game_dot, nullptr);
    CHECK(display == std::string("V\xEF\xBF\xBDspec"));

    xs::ResumeMetadata rt;
    rt.display_title = "GT race";
    rt.course_display_label = suspend_ux::suspend_display_text(latin, nullptr);
    rt.player_car_display_label = display;
    const Bytes encoded = xs::encode_resume_metadata(rt); // throws if either presentation string is not UTF-8
    const xs::ResumeMetadata parsed = xs::parse_resume_metadata(encoded);
    CHECK(parsed.course_display_label == rt.course_display_label);
    CHECK(parsed.player_car_display_label == rt.player_car_display_label);
}

TEST(suspend_ux_real_r34_display_text_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase db;
    CHECK(db.load(vfs));
    const data::Car* car = db.car("r34_gtr_v2_00");
    CHECK(car != nullptr);
    if (!car) return;
    const std::optional<Bytes> jis_data = vfs.read("font/jis2uni.dat");
    CHECK(jis_data.has_value());
    if (!jis_data) return;
    const text::JisTable jis = text::JisTable::parse(*jis_data);
    const std::string display = suspend_ux::suspend_display_text(car->latin_name, &jis);
    CHECK(display.find("\xE3\x83\xBBspec") != std::string::npos); // V・spec as real UTF-8

    xs::ResumeMetadata rt;
    rt.player_car_display_label = display;
    const xs::ResumeMetadata parsed = xs::parse_resume_metadata(xs::encode_resume_metadata(rt));
    CHECK(parsed.player_car_display_label == display);
}

TEST(suspend_ux_run_text) {
    xsusp::SuspendedRun run;
    xsusp::CheckpointProbe& p = run.probe;
    p.context.emplace(), p.identity.emplace(), p.resume.emplace(), p.launch.emplace();
    p.context->course_label = "trialmt", p.context->player_car_label = "r34";
    p.launch->mode = "go_race";
    p.resume->race_elapsed_ms = 125900;
    suspend_ux::RunText t = suspend_ux::run_text(run);
    CHECK(t.title == "GT Mode race: trialmt" && t.car == "r34"); // (no names kept: the labels)
    CHECK(t.detail.rfind("2:05 in. Suspended ", 0) == 0);
    p.resume->course_display_label = "Trial Mountain";
    p.launch->phase = 1;
    run.kind = xsusp::SaveKind::Background;
    t = suspend_ux::run_text(run);
    CHECK(t.title == "Free practice: Trial Mountain");
    CHECK(t.detail.find("background") != std::string::npos);
    CHECK(suspend_ux::elapsed_text(3725000) == "1:02:05" && suspend_ux::elapsed_text(0) == "0:00");
}

TEST(suspend_ux_launch_fits_conductor) {
    using xsusp::launch_fits_conductor;
    CHECK(launch_fits_conductor("go_race", C::SinglePlayer) && launch_fits_conductor("go_race", C::FreePractice));
    CHECK(launch_fits_conductor("single_race", C::SinglePlayer) && !launch_fits_conductor("single_race", C::FreePractice));
    CHECK(launch_fits_conductor("time_trial", C::TimeTrial) && launch_fits_conductor("free_run", C::FreeRun));
    CHECK(launch_fits_conductor("go_free_run", C::FreeRun) && launch_fits_conductor("go_license", C::License));
    CHECK(launch_fits_conductor("go_machine_test", C::MachineTest));
    CHECK(!launch_fits_conductor("go_race", C::License) && !launch_fits_conductor("free_run", C::TimeTrial));
    CHECK(!launch_fits_conductor("go_preview", C::SinglePlayer) && !launch_fits_conductor("single_race", C::Battle2P));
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
    // Measurement-gated writer policy: zstd-3 for explicit manual captures, zlib-1 for mobile background episodes.
    CHECK(suspend_ux::manual_compression_codec() == sim::exact::suspend::Compression::Zstd);
    CHECK(suspend_ux::manual_compression_level() == 3);
    CHECK(suspend_ux::background_compression_codec() == sim::exact::suspend::Compression::Zlib);
    CHECK(suspend_ux::background_compression_level() >= 1 && suspend_ux::background_compression_level() <= 9);
}
