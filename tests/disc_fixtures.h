#pragma once

// The disc's car database, program and course files for the tests, read once from the US disc
// (test_disc) or from a disc of any region (any_region_disc). Static: each test file holds its own
// copies, and a failed load stays failed (null, nullopt) for that file.

#include "test_framework.h"

#include "disc/core_image.h"
#include "game/data/car_database.h"
#include "sim/exact/program_data.h"

#include <memory>
#include <optional>
#include <string>

namespace gt3r::test {

static inline data::CarDatabase* database() {
    static data::CarDatabase db;
    static bool tried = false, ok = false;
    if (!tried) {
        tried = true;
        if (Disc* d = test_disc()) ok = db.load(d->volume());
    }
    return ok ? &db : nullptr;
}

static inline std::shared_ptr<const sim::exact::ProgramData> program() {
    static std::shared_ptr<const sim::exact::ProgramData> d;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (Disc* disc = test_disc())
            if (std::optional<Bytes> core = disc->volume().read_program())
                d = std::make_shared<const sim::exact::ProgramData>(sim::exact::ProgramData::load(CoreImage::decode(*core)));
    }
    return d;
}

// A US course file by its label ("courses/US/<label>").
static inline std::optional<Bytes> course_file(const std::string& label) {
    Disc* d = test_disc();
    const Volume::Entry* e = d ? d->volume().find("courses/US/" + label) : nullptr;
    if (!e) return std::nullopt;
    return d->volume().read(*e);
}

// The database and program of a disc of any region (any_region_disc).
namespace any_region {

static inline data::CarDatabase* database() {
    static data::CarDatabase db;
    static bool tried = false, ok = false;
    if (!tried) {
        tried = true;
        if (Disc* d = any_region_disc()) ok = db.load(d->volume());
    }
    return ok ? &db : nullptr;
}

static inline std::shared_ptr<const sim::exact::ProgramData> program() {
    static std::shared_ptr<const sim::exact::ProgramData> d;
    static bool tried = false;
    if (!tried) {
        tried = true;
        if (Disc* disc = any_region_disc())
            if (std::optional<Bytes> core = disc->volume().read_program())
                d = std::make_shared<const sim::exact::ProgramData>(sim::exact::ProgramData::load(CoreImage::decode(*core)));
    }
    return d;
}

} // namespace any_region

} // namespace gt3r::test
