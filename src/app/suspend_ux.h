#pragma once

// The app's side of suspend and resume: who writes a checkpoint (its identity), when, and what the player reads of it.
// Strict parsing/validation remains in race/suspend_checkpoint.h; this is not a save-state API.

#include "app/app.h"
#include "race/suspend_checkpoint.h"
#include "race/suspend_saves.h"
#include "race/suspend_modes.h"
#include "vfs/mod_manifest.h"

#include <string>
#include <string_view>

namespace gt3r::text { class JisTable; }

namespace gt3r::suspend_ux {

enum class ManualCaptureResultAction { StayPaused, ExitWithoutResult };
inline ManualCaptureResultAction manual_capture_result_action(bool checkpoint_written) {
    return checkpoint_written ? ManualCaptureResultAction::ExitWithoutResult : ManualCaptureResultAction::StayPaused;
}
inline const char* manual_capture_menu_item() { return "Suspend & exit"; }

// SDL dispatches lifecycle events inside the main loop's event processing, never in the middle of a race step. On Android
// WILL and DID_ENTER_BACKGROUND arrive back to back, after which the process blocks and can be killed with no further frame,
// so the race is saved inside the event itself, once for each time the game goes to the background, whichever comes first.

// Writer codec policy, fixed by measurement. Explicit manual captures use zstd-3: it is materially
// smaller than zlib-6 and several times faster across first-minutes through 24 h synthetic prefixes.
// Mobile background captures keep zlib-1: zstd-1 is faster but misses the size-regression gate.
inline sim::exact::suspend::Compression manual_compression_codec() { return sim::exact::suspend::Compression::Zstd; }
inline int manual_compression_level() { return 3; }
inline sim::exact::suspend::Compression background_compression_codec() { return sim::exact::suspend::Compression::Zlib; }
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

// Presentation-only GRTX text is UTF-8, while race-screen car/course names are GT3 game text.
// Convert at capture rather than relaxing the checkpoint schema: the disc JIS table preserves the
// real character where known; unmapped or truncated sequences deterministically become U+FFFD.
std::string suspend_display_text(std::string_view game_text, const text::JisTable* jis);
std::string elapsed_text(u64 ms); // "2:05", "1:02:05"
std::string clock_text_u64(u64 unix_seconds);

// A suspended race in words: "Race: Midfield Raceway", its car, and how far in it was and when it was saved.
struct RunText {
    std::string title, car, detail;
};
RunText run_text(const race::suspend::SuspendedRun& run);

std::array<u8, 32> sha256_array(const std::string& hex);
// Whether the checkpoint's event context still identifies the presentation launch data needed for its conductor.
// Exact simulation facts are canonical in GRCP/GSNP; this guards only the screen-level event facts (start/test type,
// time limit/results context) that are not duplicated there.
bool valid_launch_context(const data::CarDatabase& db, const race::suspend::RestoredCheckpoint& checkpoint, std::string* error);

} // namespace gt3r::suspend_ux
