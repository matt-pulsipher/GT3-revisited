#pragma once

// The self-contained race shapes exposed by the first manual suspend/resume UX. The pure mapping lives in the race layer
// so pause-menu capture, hub resume validation and tests cannot drift apart.

#include "sim/exact/race_inputs.h"

#include <string>

namespace gt3r::race::suspend {

enum class UiKind { Unsupported, SingleRace, TimeTrial, FreeRun, MachineTest, GtRace, GtFreeRun, License };

UiKind ui_kind_for_launch_mode(const std::string& mode);
UiKind ui_kind_for_conductor(sim::exact::Conductor kind);
bool supported_ui_kind(UiKind kind);
const char* ui_kind_launch_mode(UiKind kind);
const char* ui_kind_name(UiKind kind);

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
