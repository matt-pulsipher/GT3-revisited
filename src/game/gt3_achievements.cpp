#include "game/gt3_achievements.h"

#include "disc/disc.h"
#include "formats/db/gt_db.h"
#include "game/data/car_database.h"
#include "game/gt_state.h"
#include "sim/exact/race.h"

#include <algorithm>
#include <cmath>

namespace gt3r::game {
namespace {

// Direct reads and pointer roots in the set's PS2 code notes (game 2830).
// The Japanese HUD has two shorter sections. Addresses behind the pointers
// are local to this view and never point into the host process.
struct Layout {
    Region region;
    u32 id, main, race, career, tests, menu;
    const char* product;
    u32 hud(u32 field) const {
        if (region != Region::Japan) return field;
        return field - (field > 0xa400 ? 0x3014 : field > 0xa000 ? 0x3010 : 0);
    }
};
constexpr Layout layouts[] = {
    {Region::America, 0x2a2160, 0x350b10, 0x351f50, 0x352a94, 0x978430, 0x1fcbf90, "BASCUS-97102"},
    {Region::Europe,  0x2a3660, 0x352490, 0x3538e8, 0x35442c, 0x972f30, 0x1fcbf90, "BESCES-50294"},
    {Region::Japan,   0x29f828, 0x34ad10, 0x34c178, 0x34cc0c, 0x960330, 0x1fcef90, "BISCPS-15009"},
};
constexpr u32 main = 0x1000000, info = 0x1010000, conductor = 0x1030000, hud = 0x1040000;
constexpr u32 career = 0x1050000, menu = 0x1090000, entries = 0x1090100, driver = 0x1090200;

const Layout& layout(Region region) {
    return layouts[region == Region::Japan ? 2 : region == Region::Europe ? 1 : 0];
}

void profile(ra::Memory& m, Region region, const GameState* save, std::string_view event, bool champ, int arcade_garage) {
    m.word(career + 0x34, u32(arcade_garage));
    m.text(career + 0x3080c, event, 64);
    m.word(career + 0x30890, champ ? 2 : 4);
    if (!save) return;
    m.word(career + 8, save->day);
    m.wide(career + 0x18, u64(save->credits));
    m.word(career + 0x28, u32(std::clamp(save->distance_m * 0.5, 0.0, 4294967295.0)));
    m.word(career + 0x30, u32(save->ride));
    m.word(career + 0xb8, save->trophies);
    m.word(career + 0xc4, save->prize_cars);
    const u32 tests = layout(region).tests;
    for (u32 i = 0; i < save->license_tests.size(); ++i)
        m.word(tests + i * 0x154, u32(save->license_tests[i].medal));
}

u32 milliseconds(double seconds) {
    return seconds < 0 ? 0xffffffff : u32(std::llround(seconds * 1000));
}

} // namespace

ra::Client::Init gt3_achievements(const DiscInfo& disc) {
    if (disc.data.game != GameKind::Gt3) return {};
    return [region = disc.region](ra::Memory& m) {
        // rcheevos validates every direct operand, including the other
        // regions' alternative groups, as soon as the set is loaded.
        for (const Layout& l : layouts) {
            m.text(l.id, l.region == region ? l.product : "", 16);
            m.word(l.main, 0);
            m.word(l.race, 0);
            m.word(l.career, 0);
            m.word(l.menu, 0);
            for (u32 i = 0; i < kLicenseCount * kTestsPerLicense; ++i)
                m.word(l.tests + i * 0x154, 0xffffffff);
        }
        const Layout& l = layout(region);
        m.word(l.main, main);
        m.word(l.race, info);
        m.word(l.career, career);
        m.word(l.menu, menu);
        m.word(0x10000c, 1); // executable loaded (the set tests for loss of the program on reset)
        m.word(0x2f59d8, region == Region::America);
        gt3_menu(m, region, nullptr, {}, false, false);
    };
}

void gt3_menu(ra::Memory& m, Region region, const GameState* save, std::string_view event, bool champ, bool gt_menu) {
    profile(m, region, save, event, champ, -1);
    m.word(main + 8, 0);
    m.word(main + 0xc888, 0);
    m.text(main + 0x6d, gt_menu ? "gt_mode" : "", 16);
    m.word(info + 0x18, 0);
    m.wide(info + 0x20, 0);
    m.wide(info + 0x30, 0);
    m.text(menu, "", 48);
}

void gt3_race(ra::Memory& m, Region region, const GameState* save, const AchievementRace& r) {
    const Layout& l = layout(region);
    profile(m, region, save, r.event, r.championship, r.arcade_garage);
    // GT Mode writes a copy of the save at the finish. Its live records
    // catch up on leaving the results screen, possibly after several retries.
    if (r.license && r.best_medal >= 0 && r.best_medal <= 2 && r.license_slot >= 0 &&
        r.license_slot < kLicenseCount * kTestsPerLicense) {
        const u32 best = save ? u32(save->license_tests[size_t(r.license_slot)].medal) : 0xffffffff;
        m.word(l.tests + u32(r.license_slot) * 0x154, std::min(best, u32(r.best_medal)));
    }
    m.text(main + 0x6d, "", 16);
    m.text(menu, r.grid && r.championship ? "menu/qm_gt_event_champ.mbl" : "", 48);
    m.word(info + 0x18, entries);
    m.word(entries, u32(r.setup.entries.size()));
    m.wide(info + 0x20, db::id_hash(r.event));
    m.wide(info + 0x30, db::id_hash(r.course));
    m.word(info + 0x54, u32(r.setup.start_type));
    // Race entries are in car order, independent of starting position.
    for (u32 i = 0; i < 6; ++i) {
        const u32 p = info + 0x900 + 0x2160 * i;
        const auto* eq = i < r.setup.entries.size() ? &r.setup.entries[i].eq : nullptr;
        m.wide(p, eq ? eq->car : 0);
        m.word(p + 8, i == 0 ? r.paint : 0xffffffff);
        m.wide(p + 0x58, eq ? eq->part[size_t(data::TableId::FrontTire)] : 0);
        m.wide(p + 0x60, eq ? eq->part[size_t(data::TableId::RearTire)] : 0);
        m.wide(p + 0xa8, eq ? eq->part[size_t(data::TableId::TurbineKit)] : 0);
    }
    m.word(main + 8, r.grid ? 0 : conductor);
    m.word(main + 0xc888, r.grid ? 0 : hud);
    if (r.grid) return;

    m.word(conductor + 0xd4, driver);
    m.word(driver + 0x130, 0); // live play only
    m.word(conductor + 0xe380, r.flow.clock);
    // The set reads six fixed slots, also after moving to a smaller field.
    static const sim::exact::Car empty{};
    for (u32 i = 0; i < 6; ++i) {
        const auto& car = i < r.cars.size() ? r.cars[i] : empty;
        const u32 p = conductor + 0x16dc * i;
        m.word(p + 0x104c, car.pos.x.bits);
        m.word(p + 0x1050, car.pos.y.bits);
        m.word(p + 0x1054, car.pos.z.bits);
        for (u32 w = 0; w < 4; ++w) m.byte(p + 0x10d0 + w * 0xa4, car.w[w].surface);
        m.word(p + 0x13ec, car.oversteer.bits);
        m.half(p + 0x1480, u16(car.laps));
        m.byte(p + 0x1482, car.gear);
        m.word(p + 0x153c, car.hit_rumble.bits);
        m.byte(p + 0x15b7, car.g[0].flags);
    }
    m.word(0x2f59d8, r.mph);
    m.word(hud + 0x78, u32(r.completed));
    m.word(hud + 0x7c, u32(r.laps));
    m.word(hud + 0x9c, u32(r.position));
    m.word(hud + 0xc0, u32(std::clamp(r.completed, 0, 8)));
    m.word(hud + 0x208, milliseconds(r.last_lap));
    m.word(hud + 0x250, milliseconds(r.lap_time));
    m.real(hud + 0x7058, r.mph ? r.speed_kmh / 1.609344f : r.speed_kmh);
    m.real(hud + l.hud(0xa304), float(r.finished ? r.since_finish : r.flow.clock / 3000.0));
    m.text(hud + l.hud(0xa334), r.finished && !r.license ? "@finish" : "@start", 16);
    m.word(hud + l.hud(0xa498), r.license ? u32(r.flow.result) : 0);
    m.word(hud + l.hud(0xa4a4), r.license ? r.flow.result_time : 0);
    m.byte(hud + l.hud(0xa691), r.license ? (r.finished ? 2 : 1) : 0);
}

} // namespace gt3r::game
