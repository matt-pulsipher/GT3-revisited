// Focused tests for the suspend checkpoint's presentation-only GPNT paint rows: canonical-entry mapping,
// strict chunk validation and resume-side catalog resolution.

#include "test_framework.h"

#include "game/data/car_database.h"
#include "race/exact_setup.h"
#include "race/suspend_paint.h"
#include "vfs/vfs.h"

using namespace gt3r;
namespace ex = sim::exact;
namespace xs = ex::suspend;
namespace rs = race::suspend;

namespace {

ex::RaceRecord mapping_record() {
    ex::RaceRecord r;
    r.entries.resize(4);
    r.entries[0].player = true;
    r.entries[1].player = false;
    r.entries[2].player = true; // a copied ghost entry may retain the player bit; ghost_car decides its role
    r.entries[3].player = false;
    r.ghost_car = 2;
    return r;
}

} // namespace

TEST(suspend_paint_entry_mapping) {
    ex::RaceRecord r = mapping_record();
    const std::vector<int> visible{2, 4, 5};
    const std::vector<u32> rows = rs::entry_paint_indices(r, 0, 1, visible);
    CHECK(rows.size() == 4);
    CHECK(rows[0] == 2 && rows[1] == 4 && rows[2] == 2 && rows[3] == 5);

    std::vector<xs::PaintRow> paint_rows(rows.size());
    for (size_t i = 0; i < rows.size(); ++i) paint_rows[i].paint = rows[i];
    CHECK(rs::visible_paint_indices(r, 0, paint_rows) == visible);

    const std::vector<int> negative{-1, -2, 7};
    const std::vector<u32> with_unset = rs::entry_paint_indices(r, 0, 0, negative);
    CHECK(with_unset.size() == 4);
    CHECK(with_unset[0] == xs::kPaintUnset && with_unset[1] == xs::kPaintUnset);
    CHECK(with_unset[2] == xs::kPaintUnset && with_unset[3] == 7);
    for (size_t i = 0; i < paint_rows.size(); ++i) paint_rows[i].paint = with_unset[i];
    const std::vector<int> effective = rs::visible_paint_indices(r, 0, paint_rows);
    CHECK(effective.size() == 3 && effective[0] == 0 && effective[1] == 0 && effective[2] == 7);

    r.entries[3].player = true; // unsupported extra human entries are not opponent rows
    const std::vector<u32> extra_human = rs::entry_paint_indices(r, 0, 0, visible);
    CHECK(extra_human.size() == 4 && extra_human[3] == xs::kPaintUnset);
    CHECK(rs::entry_paint_indices(r, 9, 0, visible).empty());
}

TEST(suspend_paint_chunk_contract) {
    xs::PaintMetadata paint;
    paint.entries = {{1, 7}, {2, 8}};
    xs::WriteChunk gpnt{xs::tag("GPNT"),1,false,false,xs::encode_paint_metadata(paint)};
    xs::WriteChunk id{xs::tag("GTID"),1,true,false,xs::encode_identity({})};
    for (bool compressed : {false, true}) {
        std::array<xs::WriteChunk,2> chunks = {id, gpnt};
        chunks[1].compress = compressed;
        const xs::Container box = xs::parse_container(xs::write_container(chunks));
        if (!compressed) {
            const std::optional<xs::PaintMetadata> got = rs::parse_paint_chunk(box, 2);
            CHECK(got && *got == paint);
        } else {
            bool thrown = false;
            try {
                (void)rs::parse_paint_chunk(box, 2);
            } catch (const FormatError&) {
                thrown = true;
            }
            CHECK(thrown);
        }
    }
    bool thrown = false;
    std::array<xs::WriteChunk,2> chunks = {id, gpnt};
    const xs::Container box = xs::parse_container(xs::write_container(chunks));
    try {
        (void)rs::parse_paint_chunk(box, 3);
    } catch (const FormatError&) {
        thrown = true;
    }
    CHECK(thrown);
}

TEST(suspend_paint_resolution_disc) {
    Disc* disc = test::test_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    Vfs vfs(&disc->volume());
    data::CarDatabase db;
    CHECK(db.load(vfs));
    race::CarColors colors;
    CHECK(colors.load(vfs));
    const std::string label = "r34_gtr_v_99";
    const std::optional<ex::Equipment> eq = race::exact_equipment(db, {label});
    CHECK(eq.has_value());
    if (!eq) return;

    ex::RaceRecord r;
    r.entries.resize(2);
    r.entries[0].eq = *eq;
    r.entries[0].player = true;
    r.entries[1].eq = *eq;
    const std::string key = rs::entry_paint_key(db, r.entries[0]);
    const std::vector<u32>* ids = colors.ids(key);
    CHECK(ids != nullptr && ids->size() >= 2);
    if (!ids || ids->size() < 2) return;

    const std::vector<int> visible{0, 1};
    const std::vector<xs::PaintRow> rows = rs::make_paint_rows(db, colors, r, 0, 0, visible);
    CHECK(rows.size() == 2);
    CHECK(rows[0].color == (*ids)[0] && rows[1].color == (*ids)[1]);
    std::optional<std::vector<int>> resolved = rs::resolve_visible_paints(db, colors, nullptr, r, 0, rows);
    CHECK(resolved && *resolved == visible);

    std::vector<xs::PaintRow> bad = rows;
    bad[1].paint = u32(ids->size());
    bad[1].color = xs::kPaintUnset;
    CHECK(!rs::resolve_visible_paints(db, colors, nullptr, r, 0, bad));

    bad = rows;
    bad[1].color ^= 1;
    CHECK(!rs::resolve_visible_paints(db, colors, nullptr, r, 0, bad));

    bad = rows;
    bad[1].paint = xs::kPaintUnset;
    bad[1].color = xs::kPaintUnset;
    resolved = rs::resolve_visible_paints(db, colors, nullptr, r, 0, bad);
    CHECK(resolved && resolved->size() == 2 && (*resolved)[1] == 0);
}
