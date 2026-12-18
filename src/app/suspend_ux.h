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
