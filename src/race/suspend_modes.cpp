#include "race/suspend_modes.h"

namespace gt3r::race::suspend {

UiKind ui_kind_for_launch_mode(const std::string& mode) {
    if (mode == "single_race") return UiKind::SingleRace;
    if (mode == "time_trial") return UiKind::TimeTrial;
    if (mode == "free_run") return UiKind::FreeRun;
    if (mode == "go_machine_test") return UiKind::MachineTest;
    if (mode == "go_race") return UiKind::GtRace;
    if (mode == "go_free_run") return UiKind::GtFreeRun;
    if (mode == "go_license") return UiKind::License;
    return UiKind::Unsupported; // deliberately includes go_preview: endless preview/demo launches are never resumable
}

UiKind ui_kind_for_conductor(sim::exact::Conductor kind) {
    using C = sim::exact::Conductor;
    if (kind == C::SinglePlayer) return UiKind::SingleRace;
    if (kind == C::TimeTrial) return UiKind::TimeTrial;
    if (kind == C::FreeRun) return UiKind::FreeRun;
    if (kind == C::MachineTest) return UiKind::MachineTest;
    if (kind == C::FreePractice) return UiKind::GtRace;
    if (kind == C::License) return UiKind::License;
    return UiKind::Unsupported;
}

bool supported_ui_kind(UiKind kind) { return kind != UiKind::Unsupported; }

const char* ui_kind_launch_mode(UiKind kind) {
    switch (kind) {
    case UiKind::SingleRace: return "single_race";
    case UiKind::TimeTrial: return "time_trial";
    case UiKind::FreeRun: return "free_run";
    case UiKind::MachineTest: return "go_machine_test";
    case UiKind::GtRace: return "go_race";
    case UiKind::GtFreeRun: return "go_free_run";
    case UiKind::License: return "go_license";
    case UiKind::Unsupported: break;
    }
    return "";
}

const char* ui_kind_name(UiKind kind) {
    switch (kind) {
    case UiKind::SingleRace: return "Race";
    case UiKind::TimeTrial: return "Time trial";
    case UiKind::FreeRun: return "Free run";
    case UiKind::MachineTest: return "Machine test";
    case UiKind::GtRace: return "GT Mode race";
    case UiKind::GtFreeRun: return "GT Mode free run";
    case UiKind::License: return "License test";
    case UiKind::Unsupported: break;
    }
    return "Unsupported race";
}

bool launch_fits_conductor(const std::string& launch_mode, sim::exact::Conductor kind) {
    const UiKind launch = ui_kind_for_launch_mode(launch_mode), race = ui_kind_for_conductor(kind);
    if (launch == UiKind::Unsupported || race == UiKind::Unsupported) return false;
    if (kind == sim::exact::Conductor::FreePractice) return launch == UiKind::GtRace;
    if (launch == UiKind::GtRace) return race == UiKind::SingleRace;
    if (launch == UiKind::GtFreeRun) return race == UiKind::FreeRun;
    return launch == race;
}

RestoreErrorCategory restore_error_category(const std::string& error) {
    if (error.find("not a suspend checkpoint") != std::string::npos || error.find("checkpoint chunk") == 0)
        return RestoreErrorCategory::NotCheckpoint;
    if (error.find("unsupported checkpoint") != std::string::npos || error.find("checkpoint version") != std::string::npos)
        return RestoreErrorCategory::UnsupportedVersion;
    if (error.find("another disc") != std::string::npos || error.find("fingerprint") != std::string::npos ||
        error.find("program rules") != std::string::npos || error.find("video/region") != std::string::npos ||
        error.find("modified-disc") != std::string::npos || error.find("course") != std::string::npos)
        return RestoreErrorCategory::IncompatibleContent;
    if (error.find("truncated") != std::string::npos || error.find("corrupt") != std::string::npos ||
        error.find("integrity") != std::string::npos || error.find("parse") != std::string::npos)
        return RestoreErrorCategory::Corrupt;
    return RestoreErrorCategory::InternalValidation;
}

const char* restore_error_message(RestoreErrorCategory category) {
    switch (category) {
    case RestoreErrorCategory::NotCheckpoint: return "This file is not a suspended race.";
    case RestoreErrorCategory::UnsupportedVersion: return "This suspended race was saved by an incompatible version.";
    case RestoreErrorCategory::Corrupt: return "This suspended race is damaged or incomplete.";
    case RestoreErrorCategory::IncompatibleContent: return "This suspended race does not match the current game data.";
    case RestoreErrorCategory::UnsupportedRaceKind: return "This kind of race cannot be resumed yet.";
    case RestoreErrorCategory::InternalValidation: break;
    }
    return "This suspended race could not be restored.";
}

} // namespace gt3r::race::suspend
