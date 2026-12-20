#pragma once

// Presentation-only paint rows of a suspend checkpoint's optional GPNT chunk. The rows are aligned with the
// canonical race entries, while the race screen keeps visible paints player-first and then opponent-order. These
// helpers keep that mapping and the chunk's strict structural validation in one place; nothing here feeds exact
// simulation state or race_info_random().

#include "race/paint.h"
#include "sim/exact/race_record.h"
#include "sim/exact/suspend_chunks.h"
#include "sim/exact/suspend_container.h"

#include <optional>
#include <span>
#include <string>
#include <vector>

namespace gt3r::data {
class CarDatabase;
}

namespace gt3r::race {
class CustomPaints;
}

namespace gt3r::race::suspend {

namespace xs = sim::exact::suspend;

// Parses the container's optional GPNT chunk and enforces its v1 structural contract: zero or one copy,
// version 1, optional/uncompressed, strict payload shape and exactly `expected_car_count` rows. Absence is
// not an error and returns nullopt. Throws FormatError when a present chunk violates the contract.
std::optional<xs::PaintMetadata> parse_paint_chunk(const xs::Container& box, u32 expected_car_count);

// The paint key (`carcolor.db` model or mod-car key) of one canonical entry, empty when the database cannot
// resolve its car/model.
std::string entry_paint_key(const data::CarDatabase& db, const sim::exact::StartEntry& entry);

// Canonical entry paint indices from the screen's visible paints (`visible[0]` is the player, then CPU
// opponents in field/canonical order). Ghost entries copy the player; unsupported extra human entries are unset.
// Negative/no-catalog paints encode as xs::kPaintUnset. Empty when the player index is invalid.
std::vector<u32> entry_paint_indices(const sim::exact::RaceRecord& record, u32 player_entry, int player_paint,
                                     std::span<const int> visible_paints);

// Canonical GPNT rows: entry indices plus the catalog color identity at each valid disc/mod-catalog index.
std::vector<xs::PaintRow> make_paint_rows(const data::CarDatabase& db, const CarColors& colors,
                                          const sim::exact::RaceRecord& record, u32 player_entry, int player_paint,
                                          std::span<const int> visible_paints);

// The screen-order effective visible vector represented by canonical rows, without catalog validation:
// player first, then CPU opponents. The unset/default sentinel becomes visual paint 0. Empty when the shape
// or player index is invalid.
std::vector<int> visible_paint_indices(const sim::exact::RaceRecord& record, u32 player_entry,
                                       std::span<const xs::PaintRow> rows);

// Resolves canonical rows against the currently loaded paint catalogs. Returns nullopt when shape, catalog
// range or color identity does not match; the caller then uses its deterministic fallback. Resolution is only
// presentation adoption: no RNG or exact simulation state is involved.
std::optional<std::vector<int>> resolve_visible_paints(const data::CarDatabase& db, const CarColors& colors,
                                                       const CustomPaints* custom,
                                                       const sim::exact::RaceRecord& record, u32 player_entry,
                                                       std::span<const xs::PaintRow> rows);

} // namespace gt3r::race::suspend
