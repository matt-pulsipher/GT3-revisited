#include "race/suspend_paint.h"

#include "game/data/car_database.h"
#include "race/custom_paints.h"
#include "race/exact_setup.h"

#include <limits>

namespace gt3r::race::suspend {
namespace {

void need(bool ok, const char* message) {
    if (!ok) throw FormatError(message);
}

u32 encode_paint(int paint) {
    return paint >= 0 ? u32(paint) : xs::kPaintUnset;
}

int decode_paint(u32 paint) {
    return paint == xs::kPaintUnset ? 0 : int(paint);
}

} // namespace

std::optional<xs::PaintMetadata> parse_paint_chunk(const xs::Container& box, u32 expected_car_count) {
    const xs::ReadChunk* chunk = nullptr;
    unsigned count = 0;
    for (const xs::ReadChunk& c : box.chunks)
        if (c.type == xs::tag("GPNT")) ++count, chunk = &c;
    if (count == 0) return std::nullopt;
    need(count == 1, "checkpoint GPNT chunk must appear at most once");
    need(chunk->version == 1, "unsupported checkpoint paint schema");
    need(!chunk->mandatory, "checkpoint paint chunk must be optional");
    need(!chunk->compressed, "checkpoint paint chunk must be uncompressed");
    xs::PaintMetadata out = xs::parse_paint_metadata(chunk->payload);
    need(out.entries.size() == expected_car_count, "checkpoint paint count disagrees with race car count");
    return out;
}

std::string entry_paint_key(const data::CarDatabase& db, const sim::exact::StartEntry& entry) {
    const std::string label = db.label(entry.eq.car);
    if (label.empty()) return {};
    const std::string base = exact_base_car(db, label);
    const data::Car* car = base.empty() ? nullptr : db.car(base);
    const std::string model = car ? db.model_of(*car) : std::string();
    return paint_key(db, label, model);
}

std::vector<u32> entry_paint_indices(const sim::exact::RaceRecord& record, u32 player_entry, int player_paint,
                                     std::span<const int> visible_paints) {
    const size_t n = record.entries.size();
    if (n == 0 || player_entry >= n) return {};
    std::vector<u32> out(n, xs::kPaintUnset);
    const int player = !visible_paints.empty() ? visible_paints[0] : player_paint;
    out[player_entry] = encode_paint(player);

    size_t opponent = 0;
    for (size_t i = 0; i < n; ++i) {
        if (i == player_entry) continue;
        if (record.ghost_car == int(i)) {
            out[i] = out[player_entry];
            continue;
        }
        if (record.entries[i].player) continue; // unsupported extra human entries have no opponent-paint row
        const size_t visible = opponent + 1;
        ++opponent;
        if (visible < visible_paints.size()) out[i] = encode_paint(visible_paints[visible]);
    }
    return out;
}

std::vector<xs::PaintRow> make_paint_rows(const data::CarDatabase& db, const CarColors& colors,
                                          const sim::exact::RaceRecord& record, u32 player_entry, int player_paint,
                                          std::span<const int> visible_paints) {
    const std::vector<u32> indices = entry_paint_indices(record, player_entry, player_paint, visible_paints);
    std::vector<xs::PaintRow> rows(indices.size());
    for (size_t i = 0; i < indices.size(); ++i) {
        rows[i].paint = indices[i];
        rows[i].color = xs::kPaintUnset;
        if (indices[i] == xs::kPaintUnset || indices[i] > u32(std::numeric_limits<int>::max())) continue;
        const size_t key_entry = record.ghost_car == int(i) ? size_t(player_entry) : i;
        const std::string key = entry_paint_key(db, record.entries[key_entry]);
        if (!key.empty()) rows[i].color = colors.id_at(key, int(indices[i]));
    }
    return rows;
}

std::vector<int> visible_paint_indices(const sim::exact::RaceRecord& record, u32 player_entry,
                                       std::span<const xs::PaintRow> rows) {
    const size_t n = record.entries.size();
    if (n == 0 || player_entry >= n || rows.size() != n) return {};
    std::vector<int> out;
    out.reserve(n);
    out.push_back(decode_paint(rows[player_entry].paint));
    for (size_t i = 0; i < n; ++i) {
        if (i == player_entry || record.ghost_car == int(i) || record.entries[i].player) continue;
        out.push_back(decode_paint(rows[i].paint));
    }
    return out;
}

std::optional<std::vector<int>> resolve_visible_paints(const data::CarDatabase& db, const CarColors& colors,
                                                       const CustomPaints* custom,
                                                       const sim::exact::RaceRecord& record, u32 player_entry,
                                                       std::span<const xs::PaintRow> rows) {
    const size_t n = record.entries.size();
    if (n == 0 || player_entry >= n || rows.size() != n) return std::nullopt;
    for (size_t i = 0; i < n; ++i) {
        const xs::PaintRow& row = rows[i];
        if (row.paint == xs::kPaintUnset) continue;
        if (row.paint > u32(std::numeric_limits<int>::max())) return std::nullopt;
        const size_t key_entry = record.ghost_car == int(i) ? size_t(player_entry) : i;
        const std::string key = entry_paint_key(db, record.entries[key_entry]);
        if (key.empty()) return std::nullopt;
        const std::vector<u32>* ids = colors.ids(key);
        const size_t disc_count = ids ? ids->size() : 0;
        const size_t custom_count = custom ? custom->of(key).size() : 0;
        if (size_t(row.paint) >= disc_count + custom_count) return std::nullopt;
        const u32 current = size_t(row.paint) < disc_count ? colors.id_at(key, int(row.paint)) : xs::kPaintUnset;
        if (row.color != current) return std::nullopt;
    }
    std::vector<int> visible = visible_paint_indices(record, player_entry, rows);
    if (visible.empty()) return std::nullopt;
    return visible;
}

} // namespace gt3r::race::suspend
