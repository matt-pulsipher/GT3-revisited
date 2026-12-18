#pragma once

// Application glue for the first manual suspend/resume UX: production identity assembly and small presentation helpers.
// Strict parsing/validation remains in race/suspend_checkpoint.h; this is not a save-state API.

#include "app/app.h"
#include "race/suspend_checkpoint.h"
#include "race/suspend_modes.h"
#include "vfs/mod_manifest.h"

namespace gt3r::suspend_ux {

enum class ManualCaptureResultAction { StayPaused, ExitWithoutResult };
inline ManualCaptureResultAction manual_capture_result_action(bool checkpoint_written) {
    return checkpoint_written ? ManualCaptureResultAction::ExitWithoutResult : ManualCaptureResultAction::StayPaused;
}
inline const char* manual_capture_menu_item() { return "Suspend & exit"; }

// C5 mobile background capture policy. SDL dispatches lifecycle events synchronously inside the main
// loop's event processing (never mid exact-race tick), and on Android WILL/DID_ENTER_BACKGROUND arrive
// back-to-back in one call stack, after which the process blocks and can be killed with no further
// frames — so the capture runs once per backgrounding episode inside event handling itself, whichever
// of WILL or DID arrives first.

// zlib effort for background-triggered checkpoints. The container records only zlib-wrapped deflate,
// never the level; this choice is fixed by on-device measurement (docs/dev/suspend_resume.md §13a).
inline int background_compression_level() { return 1; }

struct BackgroundCaptureFacts {
    bool eligible = false;        // RaceScreen::suspend_capture_eligible()
    bool exit_transition = false; // exit fade in progress (redundant with `eligible`, explicit per design)
    bool writing = false;         // a capture is already running on this screen
};

// One best-effort capture attempt per backgrounding episode, consulted on both WILL and DID, reset on
// foreground. An ineligible check does not consume the episode's attempt; a started attempt does, even
// when it fails — a retry milliseconds later in the same episode would fail the same way, and a failed
// write never destroys the previous checkpoint.
struct BackgroundSuspendEpisode {
    bool attempted = false;
    bool take_capture(const BackgroundCaptureFacts& f) {
        if (attempted || f.writing || f.exit_transition || !f.eligible) return false;
        attempted = true;
        return true;
    }
    void foreground() { attempted = false; }
};

sim::exact::suspend::Identity identity(App& app, const sim::exact::ProgramData& program, u64 data_fingerprint);
std::string time_text_u64(u64 ms);
std::string clock_text_u64(u64 unix_seconds);
std::string card_help(const race::suspend::xs::Context& context, const race::suspend::xs::ResumeMetadata& meta,
                      bool backup);
std::array<u8, 32> sha256_array(const std::string& hex);
// Whether the checkpoint's event context still identifies the presentation launch data needed for its conductor.
// Exact simulation facts are canonical in GRCP/GSNP; this guards only the screen-level event facts (start/test type,
// time limit/results context) that are not duplicated there.
bool valid_launch_context(const data::CarDatabase& db, const race::suspend::RestoredCheckpoint& checkpoint, std::string* error);

} // namespace gt3r::suspend_ux
