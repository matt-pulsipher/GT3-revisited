#pragma once

// The kinds of race that can be suspended, shared by the pause menu, the resume's checks and the tests.

#include "sim/exact/race_inputs.h"

#include <string>

namespace gt3r::race::suspend {

enum class UiKind { Unsupported, SingleRace, TimeTrial, FreeRun, MachineTest, GtRace, GtFreeRun, License };

UiKind ui_kind_for_launch_mode(const std::string& mode);
UiKind ui_kind_for_conductor(sim::exact::Conductor kind);
bool supported_ui_kind(UiKind kind);
const char* ui_kind_launch_mode(UiKind kind);
const char* ui_kind_name(UiKind kind);
// Whether a race of this kind can come from that launch (GT Mode's races start with their free practice).
bool launch_fits_conductor(const std::string& launch_mode, sim::exact::Conductor kind);

enum class RestoreErrorCategory {
    NotCheckpoint,
    UnsupportedVersion,
    Corrupt,
    IncompatibleContent,
    UnsupportedRaceKind,
    InternalValidation,
};

RestoreErrorCategory restore_error_category(const std::string& error);
const char* restore_error_message(RestoreErrorCategory category);

} // namespace gt3r::race::suspend
