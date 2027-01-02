#include "test_framework.h"
#include "base/config.h"
#include "base/diagnostics.h"
#include "base/log_file.h"
#include "vfs/mod_archive.h"

#include <filesystem>
#include <fstream>

using namespace gt3r;

TEST(diagnostics_private_by_default) {
    namespace fs = std::filesystem;
    const auto dir = test::temp_dir("diag");
    fs::remove_all(dir);
    fs::create_directories(dir / "community");
    fs::create_directories(dir / "saves");
    const std::string secret(200, 'Z');
    std::ofstream(dir / "community/league.key") << secret;
    std::ofstream(dir / "community.key") << secret;
    std::ofstream(dir / "retroachievements.login") << secret;
    std::ofstream(dir / "saves/other.key") << secret;
    std::ofstream(dir / "saves/person.sav") << "GT3R-GTMODE 1\n" << std::string(256, 'A');
    std::ofstream(dir / log_file::file_name(false)) << "    0.123 WARN  Online: " << secret << "\n";
    std::ofstream(dir / log_file::file_name(true)) << "Crashed: " << secret << "\n";
    IniDocument config;
    config.set("online", "server", secret);
    config.set("video", "vsync", "1");
    config.set("video", "gpu", secret);
    config.set("video", "render_scale", secret);
    Diagnostics d(dir.string() + "/", config, nullptr, "PBPX_955.03", "1.10");
    d.scan((dir / "saves").string(), Diagnostics::Kind::GT3Save);
    CHECK(d.choices.size() == 2 && d.selected == 0);
    CHECK(d.contents() == "system.txt, settings.ini, current.log, previous.log");
    auto check = [&](size_t count) {
        auto zip = ZipArchive::open(d.write());
        CHECK(zip && zip->entries().size() == count);
        if (!zip) return;
        for (const auto& entry : zip->entries()) {
            CHECK(entry.name.find("person") == std::string::npos);
            auto bytes = zip->read_all(entry, 8192);
            CHECK(bytes);
            if (!bytes) continue;
            std::string text(bytes->begin(), bytes->end());
            CHECK(text.find(secret) == text.npos);
            if (entry.name == "settings.ini") CHECK(text.find("vsync = 1") != text.npos);
            if (entry.name == "current.log") CHECK(text.find("Online") != text.npos);
            if (entry.name == "previous.log") CHECK(text.find("Abnormal termination") != text.npos);
            if (entry.name == "Save.sav") CHECK(text.starts_with("GT3R-GTMODE"));
        }
    };
    check(4);
    d.selected = 1;
    CHECK(d.contents().ends_with("Save.sav"));
    check(5);
    const auto save = dir / "saves/person.sav";
    std::ofstream(save) << secret;
    CHECK(d.write().empty());
    fs::remove(save);
    CHECK(d.write().empty());
    std::error_code ec;
    std::ofstream(dir / "other") << "GT3R-GTMODE 1\n" << secret;
    fs::create_symlink(dir / "other", save, ec);
    if (!ec) CHECK(d.write().empty());
    fs::remove_all(dir);
}

TEST(diagnostics_game_attachments) {
    namespace fs = std::filesystem;
    const auto dir = test::temp_dir("diagnostics-games");
    fs::remove_all(dir);
    fs::create_directories(dir);
    const auto folder = dir.string() + "/";
    auto file = [&](std::string name, std::string magic) {
        std::ofstream(folder + name, std::ios::binary) << magic << std::string(256, 'x');
    };
    file("example.gt3replay", "GT3RRPL1");
    file("example.gt4rrep", "GT4RRPL2");
    file("example.ttrp", "GT4RRPL2");
    file("rider-1.ttr", "[tt]\nversion = 1\n");
    file("BASCUS-97328GAMEDATA", "game");
    file("garage", "garage");
    file("other.key", "private");
    Diagnostics d(folder, {}, nullptr, "", "");
    for (auto kind : {Diagnostics::Kind::GT3Replay, Diagnostics::Kind::GT4Replay,
                      Diagnostics::Kind::Ride, Diagnostics::Kind::Rider}) d.scan(folder, kind);
    d.add_card(folder + "BASCUS-97328GAMEDATA", "memorycard");
    CHECK(d.choices.size() == 6);
    for (size_t i = 1; i < d.choices.size(); ++i) {
        d.selected = i;
        const auto path = d.write();
        auto zip = ZipArchive::open(path);
        CHECK(zip && zip->entries().size() == (i == 5 ? 4u : 3u));
        zip.reset();
        if (!path.empty()) fs::remove(path);
    }
    fs::remove_all(dir);
}
