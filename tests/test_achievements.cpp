#include "test_framework.h"

#include "achievements/account.h"
#include "achievements/client.h"
#include "achievements/disc_hash.h"
#include "app/achievements_ui.h"
#include "base/app_identity.h"
#include "formats/db/gt_db.h"
#include "game/gt3_achievements.h"
#include "game/gt_mode.h"
#include "game/gt_state.h"
#include "sim/exact/race.h"

#include <algorithm>
#include <chrono>
#include <thread>

using namespace gt3r;

namespace {

// Smallest sector layout needed by rcheevos' PS2 reader. No game data.
struct TestDisc : Reader {
    std::string name = "test.chd";
    Bytes bytes = Bytes(20 * kSectorSize);
    TestDisc() {
        bytes[16 * kSectorSize + 158] = 17;
        auto entry = [&](size_t offset, std::string_view name, u8 sector, u8 length) {
            auto* p = bytes.data() + 17 * kSectorSize + offset;
            p[0] = 64;
            p[2] = sector;
            p[10] = length;
            p[32] = u8(name.size());
            std::memcpy(p + 33, name.data(), name.size());
        };
        entry(0, "SYSTEM.CNF", 18, 32);
        entry(64, "TEST.ELF", 19, 3);
        constexpr char boot[] = "BOOT2 = cdrom0:\\TEST.ELF;1\n";
        std::memcpy(bytes.data() + 18 * kSectorSize, boot, sizeof boot);
        std::memcpy(bytes.data() + 19 * kSectorSize, "abc", 3);
    }
    u64 size() const override { return bytes.size(); }
    const std::string& path() const override { return name; }
    void read_at(u64 pos, void* dest, size_t length) override {
        if (pos + length > size()) throw FormatError("truncated");
        std::memcpy(dest, bytes.data() + pos, length);
    }
};

// Synthetic server set. Exercise the actual rcheevos parser, indirect reads,
// prior unlocks, validation and award queue without connecting to an account.
constexpr auto kSet = R"({
 "Success":true,"GameId":42,"Title":"Test","ConsoleId":21,"ImageIconUrl":"https://example.org/icon.png",
 "RichPresenceGameId":42,"RichPresencePatch":"","Sets":[{
 "AchievementSetId":7,"GameId":42,"Title":null,"Type":"core","ImageIconUrl":"https://example.org/icon.png",
 "Achievements":[
 {"ID":1,"Title":"Prior","Description":"Previously earned","Flags":3,"Points":1,"MemAddr":"0xH0100=1","Author":"Test","BadgeName":"00001","Created":1,"Modified":2},
 {"ID":2,"Title":"Two hits","Description":"Read a byte twice","Flags":3,"Points":2,"MemAddr":"I:0xX0104_0xH0001=3.2.","Author":"Test","BadgeName":"00002","Created":1,"Modified":2},
 {"ID":3,"Title":"Missing","Description":"Unknown address","Flags":3,"Points":3,"MemAddr":"0xH9999=0","Author":"Test","BadgeName":"00003","Created":1,"Modified":2}],
 "Leaderboards":[{"ID":4,"Title":"Ignored","Description":"Leaderboard","Mem":"STA:0xH0100=1::CAN:0xH0100=2::SUB:0xH0100=3::VAL:0xH0100","Format":"SCORE"}]
 }]})";

struct Server {
    std::vector<ra::Request> requests;
    std::string set = kSet;
    ra::Response operator()(const ra::Request& r) {
        requests.push_back(r);
        if (r.body.starts_with("r=login2&")) return {200, R"({"Success":true,"User":"Player","Token":"sessiontoken","Score":0,"Messages":0})"};
        if (r.body.starts_with("r=achievementsets&")) return {200, set};
        if (r.body.starts_with("r=startsession&"))
            return {200, R"({"Success":true,"HardcoreUnlocks":[{"ID":1,"When":1234567890}],"Unlocks":[]})"};
        if (r.body.starts_with("r=awardachievement&"))
            return {200, R"({"Success":true,"Score":1,"SoftcoreScore":2,"AchievementID":2,"AchievementsRemaining":1})"};
        return {400, R"({"Success":false,"Error":"Unexpected call"})"};
    }
};

void settle(ra::Client& client) {
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(3);
    while (client.busy() && std::chrono::steady_clock::now() < limit) {
        client.idle(0);
        std::this_thread::yield();
    }
    CHECK(!client.busy());
}

void map(ra::Memory& ram) {
    ram.byte(0x100, 0);
    ram.word(0x104, 0x1000);
    ram.byte(0x1001, 0);
}

} // namespace

TEST(achievements_memory) {
    ra::Memory m;
    u8 bytes[8]{};
    CHECK(!m.read(0, bytes, 1));
    m.wide(4093, 0x0123456789abcdefULL);
    CHECK(m.read(4093, bytes, 8) == 8);
    CHECK(rd64(bytes, 0) == 0x0123456789abcdefULL);
    CHECK(!m.read(4092, bytes, 4));
    CHECK(!m.read(4099, bytes, 4));
    CHECK(rd64(bytes, 0) == 0x0123456789abcdefULL); // no partial data on a failed read
    CHECK(!m.read(0xfffffffe, bytes, 4));
    m.wide(0xfffffffc, 0x12345678abcdef12ULL);
    CHECK(!m.read(0, bytes, 4));
    m.wide(ra::Memory::size - 4, 1);
    CHECK(!m.read(ra::Memory::size - 4, bytes, 4));
    m.text(0x123, "name", 6);
    m.text(0x123, "x", 6);
    CHECK(m.read(0x123, bytes, 6) == 6);
    CHECK(rd32(bytes, 0) == 'x');
    m.clear();
    CHECK(!m.read(4093, bytes, 1));
}

TEST(achievements_hash) {
    TestDisc disc;
    CHECK(ra::disc_hash(disc) == "5080209c42d00655cae6995d4dd7b400");
    disc.bytes.resize(19 * kSectorSize);
    CHECK(ra::disc_hash(disc).empty());
}

TEST(achievements_disc) {
    auto* disc = test::any_region_disc();
    if (!disc) SKIP("needs GT3R_DISC");
    const auto hash = ra::disc_hash(disc->iso().sectors());
    CHECK(hash.size() == 32);
    const auto& info = disc->info();
    if (info.modified || info.data.game != GameKind::Gt3) return;
    if (info.serial == "PBPX_955.03") CHECK(hash == "e045f70c83ffb018dc0d2e417abb84d2");
    if (info.serial == "SCUS_971.02") CHECK(hash == "13da89de8380b93a7f92ff27a7f37e4e");
    if (info.serial == "SCES_502.94" && info.version != "2.00") CHECK(hash == "9158cb82999d6045b59f23f83cfe63e1");
    if (info.serial == "SCPS_150.09") CHECK(hash == "e6cc513c75a85af58802bd2eb40833aa");
}

TEST(achievements_casual) {
    TestDisc disc;
    Server server;
    ra::Client c;
    const std::string dir = test::temp_dir("ra").string() + "/";
    c.start(dir, true, std::ref(server));
    c.open_disc(disc, map);
    c.idle(1);
    CHECK(server.requests.empty());
    CHECK(!c.memory());
    c.sign_in("Player", "temporary", true);
    settle(c);
    CHECK(c.signed_in());
    CHECK(c.active());
    if (!c.active()) return;
    CHECK(c.account() == "Player");
    const auto items = c.list();
    CHECK(items.size() == 3);
    CHECK(std::ranges::any_of(items, [](auto& a) { return a.id == 1 && a.unlocked; }));
    CHECK(std::ranges::any_of(items, [](auto& a) { return a.id == 3 && a.unsupported; }));
    c.idle(5);
    c.frame();
    c.memory()->byte(0x100, 1);
    c.memory()->byte(0x1001, 3);
    c.frame();
    CHECK(!c.notice());
    c.idle(0.01); // a paused frame must not count
    CHECK(!c.notice());
    c.frame();
    CHECK(c.notice() && c.notice()->detail == "Two hits");
    c.memory()->byte(0x100, 3);
    c.frame();
    c.frame();
    c.shutdown();
    CHECK(!c.memory());
    CHECK(server.requests.size() == 4);
    for (const auto& request : server.requests) {
        CHECK(request.url == "https://retroachievements.org/dorequest.php");
        CHECK(request.agent.starts_with("GT3Revisited/"));
        CHECK(request.agent.find(") rcheevos/") != std::string::npos);
        CHECK(request.body.find("&h=1") == std::string::npos);
        CHECK(request.body.find("submitlbentry") == std::string::npos);
    }
    if (server.requests.size() == 4) {
        CHECK(server.requests[1].body.find("&m=5080209c42d00655cae6995d4dd7b400") != std::string::npos);
        CHECK(server.requests[2].body.find("&h=0&") != std::string::npos);
        CHECK(server.requests[3].body.find("&a=2&h=0&") != std::string::npos);
    }
    auto file = read_host_file(dir + "retroachievements.login");
    CHECK(file && std::string(file->begin(), file->end()) == "Player\nsessiontoken");
    server.requests.clear();
    c.start(dir, false, std::ref(server));
    c.open_disc(disc, map);
    c.sign_in("Player", "ignored", false);
    c.idle(1);
    c.shutdown();
    CHECK(server.requests.empty());
    c.start(dir, true, std::ref(server));
    settle(c);
    CHECK(c.signed_in() && !c.active());
    CHECK(server.requests.size() == 1 && server.requests[0].body.find("&t=sessiontoken") != std::string::npos);
    c.open_disc(disc, {});
    CHECK(!c.active() && !c.busy());
    c.open_disc(disc, map);
    c.close_disc();
    c.sign_out();
    CHECK(!c.signed_in() && c.list().empty());
    CHECK(!host_path_exists(dir + "retroachievements.login"));
}

TEST(achievements_saved_login_recovery) {
    const std::string dir = test::temp_dir("ra-login").string() + "/";
    const std::string path = ra::Account::path_for(dir);
    const ra::Account saved{"Player", "sessiontoken"};
    CHECK(saved.save(path));
    Server server;
    bool online = false;
    ra::Client c;
    c.start(dir, true, [&](const ra::Request& r) {
        return online ? server(r) : ra::Response{};
    });
    settle(c);
    CHECK(!c.signed_in() && c.account() == "Player");
    CHECK(ra::Account::read(path).token == saved.token);
    online = true;
    c.retry();
    settle(c);
    CHECK(c.signed_in());
    CHECK(server.requests.size() == 1 && server.requests[0].body.find("&t=sessiontoken") != std::string::npos);
    c.shutdown();
    c.start(dir, true, [](const ra::Request&) {
        return ra::Response{403, R"({"Success":false,"Error":"Expired","Status":401,"Code":"expired_token"})"};
    });
    settle(c);
    CHECK(!c.signed_in() && c.account().empty());
    CHECK(!host_path_exists(path));
    CHECK(saved.save(path));
    c.start(dir, true, [](const ra::Request&) { return ra::Response{}; });
    settle(c);
    c.sign_out();
    CHECK(c.account().empty() && !host_path_exists(path));
}

TEST(achievements_previous_casual_unlock) {
    TestDisc image;
    Server server;
    ra::Client c;
    c.start("", true, [&](const ra::Request& request) {
        if (request.body.starts_with("r=startsession&"))
            return ra::Response{200, R"({"Success":true,"HardcoreUnlocks":[],"Unlocks":[{"ID":2,"When":1234567890}]})"};
        return server(request);
    });
    c.open_disc(image, map);
    c.sign_in("Player", "temporary", false);
    settle(c);
    CHECK(c.active());
    if (!c.active()) return;
    CHECK(std::ranges::any_of(c.list(), [](const auto& a) { return a.id == 2 && a.unlocked; }));
    c.idle(5);
    c.frame();
    c.memory()->byte(0x1001, 3);
    c.frame();
    c.frame();
    CHECK(!c.notice());
    c.shutdown();
    CHECK(std::ranges::none_of(server.requests, [](const auto& r) { return r.body.starts_with("r=awardachievement&"); }));
}

TEST(achievements_challenge) {
    TestDisc image;
    Server server;
    const std::string old = "I:0xX0104_0xH0001=3.2.";
    server.set.replace(server.set.find(old), old.size(), "0xH0100=1_T:0xH1001=3");
    ra::Client c;
    c.start("", true, std::ref(server));
    c.open_disc(image, map);
    c.sign_in("Player", "temporary", false);
    settle(c);
    CHECK(c.active());
    if (!c.active()) return;
    c.idle(5);
    c.frame();
    c.memory()->byte(0x100, 1);
    c.frame();
    CHECK(c.challenge() == "Two hits" && !c.notice());
    c.memory()->byte(0x100, 0);
    c.frame();
    CHECK(c.challenge().empty());
    c.memory()->byte(0x100, 1);
    c.frame();
    c.memory()->byte(0x1001, 3);
    c.frame();
    CHECK(c.challenge().empty() && c.notice() && c.notice()->detail == "Two hits");
}

TEST(achievements_password_input) {
    std::string value;
    SDL_Event e{};
    e.type = SDL_EVENT_TEXT_INPUT;
    const std::string secret = std::string(78, 'x') + "!@#%+\xc3\xa9";
    e.text.text = secret.c_str();
    text_field_event(e, value, false, true);
    CHECK(value == secret);
    e.type = SDL_EVENT_KEY_DOWN;
    e.key.key = SDLK_BACKSPACE;
    text_field_event(e, value, false, true);
    CHECK(value == secret.substr(0, secret.size() - 2));
    // A pad can enter symbols without a physical keyboard or clipboard.
    TextKeyboard keys;
    keys.open("Password", "Done", false, TextKeyboard::Layout::Password);
    MenuInput menu;
    value.clear();
    auto press = [&](PadButton button) {
        PadState down;
        down.buttons = u16(1u << unsigned(button));
        menu.update({}, 1.0 / 60);
        menu.update(down, 1.0 / 60);
        return keys.update(menu, {}, value);
    };
    press(PadButton::Up); // Done -> Delete
    press(PadButton::Left);
    press(PadButton::Left);
    press(PadButton::Cross); // Symbols
    press(PadButton::Down);
    press(PadButton::Down); // wrap to digits
    press(PadButton::Cross);
    CHECK(value.size() == 1 && value.find_first_of("!@#$%^&*()") != std::string::npos);
    press(PadButton::Square);
    CHECK(value.empty());

    // The same key is Default for a mod value and Space for a password.
    // Reopening the keyboard must also clear the symbol shift.
    keys.open("Intensity", "Done", false, TextKeyboard::Layout::Setting);
    press(PadButton::Up);
    press(PadButton::Left);
    CHECK(press(PadButton::Cross) == TextKeyboard::Result::Default);
    CHECK(value.empty() && !keys.is_open());
    keys.open("Password", "Done", false, TextKeyboard::Layout::Password);
    press(PadButton::Up);
    press(PadButton::Left);
    CHECK(press(PadButton::Cross) == TextKeyboard::Result::None);
    CHECK(value == " " && keys.is_open());
    press(PadButton::Down);
    press(PadButton::Down);
    press(PadButton::Cross);
    CHECK(value.size() == 2 && value[1] >= '0' && value[1] <= '9');
}

TEST(achievements_change_disc) {
    TestDisc image;
    Server server;
    ra::Client c;
    c.start("", true, std::ref(server));
    c.sign_in("Player", "temporary", false);
    settle(c);
    c.open_disc(image, map);
    c.idle(0); // the set request can be in flight
    c.close_disc();
    c.open_disc(image, map);
    settle(c);
    CHECK(c.active());
    if (!c.active()) return;
    c.idle(5);
    c.frame();
    c.memory()->byte(0x1001, 3);
    c.frame(); // first hit
    c.reset_progress();
    c.memory()->byte(0x1001, 0);
    c.frame();
    c.memory()->byte(0x1001, 3);
    c.frame();
    CHECK(!c.notice());
    c.frame();
    CHECK(c.notice() && c.notice()->detail == "Two hits");
    c.sign_out();
    CHECK(!c.active() && !c.signed_in() && !c.notice());
    CHECK(std::count_if(server.requests.begin(), server.requests.end(), [](const auto& r) {
        return r.body.starts_with("r=awardachievement&");
    }) == 1);
}

TEST(achievements_swap_during_sync) {
    TestDisc image;
    Server server;
    ra::Client c;
    int attempts = 0;
    c.start("", true, [&](const ra::Request& request) -> ra::Response {
        if (!request.body.starts_with("r=awardachievement&")) return server(request);
        server.requests.push_back(request);
        // rcheevos retries once immediately and schedules a second retry.
        if (++attempts < 3) return {};
        return {200, R"({"Success":true,"Score":1,"SoftcoreScore":2,"AchievementID":2,"AchievementsRemaining":0})"};
    });
    c.open_disc(image, map);
    c.sign_in("Player", "temporary", false);
    settle(c);
    CHECK(c.active());
    if (!c.active()) return;
    c.frame();
    c.memory()->byte(0x1001, 3);
    c.frame();
    c.frame();
    c.close_disc(); // last award is queued, original image can be released
    CHECK(!c.active() && !c.memory() && c.sync_pending());
    TestDisc next;
    next.bytes[19 * kSectorSize] = 'z';
    bool initialized = false;
    c.open_disc(next, [&](ra::Memory& m) { initialized = true; map(m); });
    CHECK(!initialized);
    const auto limit = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!c.active() && std::chrono::steady_clock::now() < limit) {
        c.idle(0);
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    CHECK(c.active() && initialized && !c.sync_pending());
    c.shutdown();
    CHECK(attempts == 3);
    CHECK(server.requests.size() == 8);
    if (server.requests.size() == 8) {
        for (size_t i = 3; i < 6; ++i) CHECK(server.requests[i].body.find("&a=2&h=0&") != std::string::npos);
        CHECK(server.requests[6].body.starts_with("r=achievementsets&"));
        CHECK(server.requests[6].body.find("&m=" + ra::disc_hash(next)) != std::string::npos);
        CHECK(server.requests[7].body.starts_with("r=startsession&"));
    }
}

TEST(achievements_offline) {
    ra::Client c;
    c.start("", true, [](const ra::Request&) { return ra::Response{}; });
    c.sign_in("Player", "dummy", false);
    settle(c);
    CHECK(!c.signed_in() && !c.active());
    CHECK(c.status().find("dummy") == std::string::npos);
}

TEST(achievements_gt3_layouts) {
    DiscInfo disc;
    disc.data.game = GameKind::Concept;
    CHECK(!game::gt3_achievements(disc));
    disc.data.game = GameKind::Gt3;
    struct RegionTest { Region region; u32 id, main, event, save, tests, menu, label, result, state; };
    for (const RegionTest& r : {
        RegionTest{Region::America, 0x2a2160, 0x350b10, 0x351f50, 0x352a94, 0x978430, 0x1fcbf90, 0xa334, 0xa498, 0xa691},
        RegionTest{Region::Europe, 0x2a3660, 0x352490, 0x3538e8, 0x35442c, 0x972f30, 0x1fcbf90, 0xa334, 0xa498, 0xa691},
        RegionTest{Region::Japan, 0x29f828, 0x34ad10, 0x34c178, 0x34cc0c, 0x960330, 0x1fcef90, 0x7324, 0x7484, 0x767d}
    }) {
        disc.region = r.region;
        ra::Memory m;
        game::gt3_achievements(disc)(m);
        auto read = [&](u32 p, u32 width = 4) {
            u8 buf[4]{};
            CHECK(m.read(p, buf, width) == width);
            return rd32(buf, 0);
        };
        CHECK(read(r.id, 1) == 'B');
        CHECK(read(r.tests) == 0xffffffff);
        const u32 main = read(r.main), info = read(r.event), career = read(r.save);
        CHECK(read(main + 8) == 0 && read(info + 0x18) == 0);
        game::GameState save;
        save.distance_m = 2468;
        sim::exact::RaceSetup setup;
        setup.entries.resize(2);
        setup.entries[1].eq.car = 0x123456789abcdef0ULL;
        sim::exact::RaceFlow flow;
        std::array<sim::exact::Car, 2> cars{};
        cars[0].w[3].surface = 3;
        cars[0].hit_rumble = ee::F(0.75f);
        cars[1].laps = 2;
        game::AchievementRace frame{"test_event", "course", setup, cars, flow};
        frame.grid = frame.championship = true;
        game::gt3_race(m, r.region, &save, frame);
        CHECK(read(read(r.menu) + 15) == 0x68635f74); // the championship quick menu
        CHECK(read(career + 0x30890) == 2);
        CHECK(read(career + 0x28) == 1234);
        CHECK(read(info + 0x20) == u32(db::id_hash(frame.event)));
        CHECK(read(info + 0x2a60) == 0x9abcdef0);
        frame.grid = false;
        frame.license = true;
        game::gt3_race(m, r.region, &save, frame);
        const u32 sim = read(main + 8), hud = read(main + 0xc888);
        CHECK(read(sim + 0x12bc, 1) == 3);
        CHECK(read(sim + 0x153c) == 0x3f400000);
        CHECK(read(sim + 0x16dc + 0x1480, 2) == 2);
        CHECK(read(hud + 0x208) == 0xffffffff);
        CHECK(read(hud + r.state, 1) == 1);
        frame.finished = true;
        flow.result = 2;
        flow.result_time = 9876;
        frame.license_slot = game::GtMode::license_test_slot("L0B0008");
        frame.best_medal = 0;
        game::gt3_race(m, r.region, &save, frame);
        CHECK(read(hud + r.state, 1) == 2 && read(hud + r.result) == 2);
        CHECK(read(hud + r.result + 12) == 9876);
        CHECK(read(r.tests + 7 * 0x154) == 0);
        CHECK(save.license_tests[7].medal == game::Medal::None);
        save.license_tests[7].medal = game::Medal::Gold;
        frame.best_medal = 2;
        game::gt3_race(m, r.region, &save, frame);
        CHECK(read(r.tests + 7 * 0x154) == 0); // a slower retry cannot demote the record
        frame.license = false;
        frame.last_lap = 123.456;
        game::gt3_race(m, r.region, &save, frame);
        CHECK(read(hud + 0x208) == 123456);
        CHECK(read(hud + r.label) == 0x6e696640); // @fin
        game::gt3_menu(m, r.region, &save, {}, false, true);
        CHECK(read(main + 8) == 0 && read(main + 0xc888) == 0 && read(info + 0x18) == 0);
        CHECK(read(main + 0x6d) == 0x6d5f7467);
        setup.entries.resize(1);
        frame.cars = frame.cars.first(1);
        game::gt3_race(m, r.region, &save, frame);
        CHECK(read(info + 0x2a60) == 0 && read(sim + 0x16dc + 0x1480, 2) == 0);
    }
}

TEST(achievements_gt3_award) {
    TestDisc image;
    Server server;
    // Use an indirect HUD byte and a previous-frame medal. A menu, the
    // initial race tick and an unsuccessful attempt cannot satisfy both.
    const std::string pattern = "I:0xX0104_0xH0001=3.2.";
    server.set.replace(server.set.find(pattern), pattern.size(),
                       "I:0xX350b10_I:0xX00c888_0xH00a691=2_d0xX978430=4294967295_0xX978430=1");
    ra::Client client;
    client.start("", true, std::ref(server));
    client.open_disc(image, game::gt3_achievements(DiscInfo{}));
    client.sign_in("Player", "test", false);
    settle(client);
    CHECK(client.active());
    if (!client.active()) return;
    client.idle(5);
    game::GameState save;
    sim::exact::RaceSetup setup;
    setup.entries.resize(1);
    sim::exact::RaceFlow flow;
    game::AchievementRace frame{"test", "course", setup, {}, flow};
    frame.license = true;
    auto tick = [&] {
        game::gt3_race(*client.memory(), Region::America, &save, frame);
        client.frame();
    };
    client.frame();
    tick();
    frame.finished = true;
    flow.result = -1;
    tick();
    CHECK(!client.notice());
    frame.finished = false;
    tick();
    frame.finished = true;
    frame.license_slot = game::GtMode::license_test_slot("L0B0001");
    frame.best_medal = 1;
    flow.result = 3;
    tick();
    CHECK(client.notice() && client.notice()->detail == "Two hits");
    tick();
    client.shutdown();
    CHECK(server.requests.size() == 4);
}
