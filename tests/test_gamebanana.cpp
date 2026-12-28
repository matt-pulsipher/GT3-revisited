// No network, user files, disc or launcher required.
#include "test_framework.h"
#include "app/mod_browser.h"
#include <thread>
#include "base/config.h"
#include "base/file.h"
#include "vfs/gamebanana_install.h"
#include "vfs/vfs.h"
#include <fstream>

using namespace gt3r;
using namespace gt3r::gb;
namespace {
namespace fs = std::filesystem;
Bytes blob(std::string_view text) {
    return {text.begin(), text.end()};
}
std::string read(const fs::path& p) {
    std::ifstream stream(p);
    return {std::istreambuf_iterator<char>(stream), {}};
}
template <class F> bool refused(F work) {
    try {
        work();
    } catch (const std::exception&) {
        return true;
    }
    return false;
}

std::string entry(int game, int id) {
    return R"("_sModelName":"Mod","_sName":"Ocean Sky","_sInitialVisibility":"show","_aRootCategory":{"_sName":"Shaders"},"_aGame":{"_idRow":)" +
           std::to_string(game) + R"(},"_idRow":)" + std::to_string(id);
}
std::string listing(int game, int page) {
    return R"({"_aMetadata":{"_nRecordCount":2,"_nPerpage":1},"_aRecords":[{)" + entry(game, page) + R"(,"_tsDateModified":)" +
           std::to_string(page * 10) + "}]}";
}
std::string file(int id, size_t size, std::string name = "blue-sky.zip", std::string state = "done",
                 std::string result = "clean") {
    return R"({"_sAnalysisState":"done","_sAnalysisResult":"ok","_sAvState":")" + state + R"(","_sAvResult":")" + result +
           R"(","_sFile":")" + name + R"(","_sDownloadUrl":"https://gamebanana.com/dl/)" + std::to_string(id) + R"(","_idRow":)" +
           std::to_string(id) + R"(,"_tsDateAdded":)" + std::to_string(id * 10) + R"(,"_nFilesize":)" + std::to_string(size) +
           "}";
}
std::string submission(std::string files) {
    return "{" + entry(26834, 1) +
           R"(,"_sText":"<p>Sky &amp; water</p>","_sVersion":"2","_aCredits":[{"_aAuthors":[{"_sName":"A"}]}],"_aFiles":[)" +
           files + "]}";
}
const std::string ini = "[mod]\nid = shader.example\nname = Blue Sky\npriority = 5\n[shader.parameters]\nstrength = 1\n";
struct Store {
    fs::path root = test::temp_dir("gb");
    std::string data = root.generic_string() + "/";
    fs::path mods = root / "mods";
    Bytes zip = write_zip({{"mod.ini", blob(ini)}, {"shaders/sky.glsl", blob("one")}});
    int id = 5, calls = 0;
    std::string name = "blue-sky.zip", redirect = "https://files.gamebanana.com/mods/sky.zip";
    bool interrupt = false;
    Job job;
    Client client{26834, [this](const std::string& url, const Job&, const Sink& sink) -> Response {
                      ++calls;
                      if (url.ends_with("ProfilePage"))
                          sink(blob(profile()));
                      else if (url.starts_with("https://gamebanana.com/dl/"))
                          return {302, redirect};
                      else if (url.starts_with("https://files.gamebanana.com/"))
                          return {302, "https://filecache42.gamebanana.com/mods/sky.zip"};
                      else {
                          CHECK(url == "https://filecache42.gamebanana.com/mods/sky.zip");
                          if (interrupt)
                              sink(ByteSpan(zip).first(5));
                          else
                              sink(zip);
                      }
                      return {200, {}};
                  }};
    std::string profile() const { return submission(file(id, zip.size(), name)); }
    Mod mod() const { return parse_detail(26834, 1, profile()); }
    std::shared_ptr<Preview> stage() {
        auto m = mod();
        return prepare(job, client, data, m, m.files.front());
    }
    void install() {
        auto p = stage();
        commit(job, data, *p);
    }
};
} // namespace

TEST(gamebanana_api_paging_filters_cache_and_game) {
    int calls = 0;
    Job job;
    Client c(26838, [&](auto& url, auto&, const Sink& sink) -> Response {
        ++calls;
        CHECK(url.find("Generic_Game%5D=26838") != url.npos);
        sink(blob(listing(26838, url.back() - '0')));
        return {200, {}};
    });
    CHECK(calls == 0);
    auto catalog = c.catalog(job);
    CHECK(catalog.size() == 2);
    CHECK(c.catalog(job).size() == 2 && calls == 2);
    CHECK(filter(catalog, Sort::Updated, "oCeAn", "Shaders").front().id == 2);
    CHECK(filter(catalog, Sort::Popular, "", "Cars").empty());
    CHECK(parse_page(26837, 1, listing(26838, 1)).mods.empty());
    auto rated = listing(26834, 1);
    rated.insert(rated.find("\"_sName\""), R"("_bHasContentRatings":true,)");
    CHECK(parse_page(26834, 1, rated).mods.empty());
    CHECK(refused([&] { parse_page(26834, 1, "<html>"); }));
    CHECK(refused([&] { parse_detail(26838, 1, submission("")); }));
    CHECK(refused([&] { parse_detail(26834, 2, submission("")); }));
    CHECK(!decode(blob("no picture")));
}
TEST(gamebanana_multiple_files_scan_and_updates) {
    auto m = parse_detail(26834, 1,
                          submission(file(1, 256) + "," + file(2, 400, "other.zip", "pending") + "," + file(3, 400, "extra.rar") +
                                     "," + file(4, 400, "test.zip", "done", "infected") + "," + file(5, 400, "../escape.zip")));
    CHECK(m.files.size() == 5);
    CHECK(m.text == "Sky & water");
    CHECK(m.credits == "A");
    CHECK(m.files[0].blocked.empty());
    for (size_t i = 1; i < m.files.size(); ++i)
        CHECK(!m.files[i].blocked.empty());
    CHECK(!newer(m, 1, 10));
    CHECK(newer(m, 7, 5));
    CHECK(!newer(m, 7, 0));
}
TEST(gamebanana_rate_limit_offline_and_redirects) {
    Job job;
    int count = 0;
    Client limited(26834, [&](auto&, auto&, auto&) -> Response {
        ++count;
        return {429, {}};
    });
    CHECK(refused([&] { limited.catalog(job); }));
    CHECK(refused([&] { limited.catalog(job); }));
    CHECK(count == 1);
    Client offline(26834, [](auto&, auto&, auto&) -> Response { return {}; });
    CHECK(refused([&] { offline.catalog(job); }));
    Store s;
    for (auto bad : {"http://files.gamebanana.com/mods/a.zip", "https://files.gamebanana.com.evil.com/mods/b.zip",
                     "https://filecache2.gamebanana.com@other.test/mods/c.zip", "https://files.gamebanana.com/mods/../a.zip"}) {
        s.redirect = bad;
        s.calls = 0;
        CHECK(refused([&] { s.stage(); }));
        CHECK(s.calls == 2);
    }
}
TEST(gamebanana_untrusted_archive_and_manifestless) {
    Store s;
    for (auto bad : {"../evil", "files/tool.EXE", "files/lib.so.2", "files/malicious.dll ", "files/CON", "files/evil.js",
                     "files/a:stream"}) {
        s.zip = write_zip({{"mod.ini", blob(ini)}, {bad, blob("x")}});
        CHECK(refused([&] { s.stage(); }));
    }
    s.zip = write_zip({{"files/x", blob("MZbinary")}});
    CHECK(refused([&] { s.stage(); }));
    s.zip = write_zip({{"mod.ini", blob("[mod]\npcsx2_folder = /tmp\n")}});
    CHECK(refused([&] { s.stage(); }));
    s.zip = write_zip({{"files/patch", blob("patch")}});
    s.install();
    CHECK(read(s.mods / "blue-sky/files/patch") == "patch");
}
TEST(gamebanana_update_preserves_identity_settings_and_local_changes) {
    Store s;
    auto first = s.stage();
    CHECK(!fs::exists(s.mods / "blue-sky"));
    commit(s.job, s.data, *first);
    auto dest = s.mods / "blue-sky";
    std::ofstream(s.root / "config.ini") << "[mods]\nblue-sky = off\n";
    auto config = IniDocument::load((dest / "mod.ini").string());
    config->set("mod", "priority", "9");
    config->set("shader.parameters", "strength", "3");
    CHECK(config->save((dest / "mod.ini").string()));
    s.id = 6;
    s.name = "renamed-v2.zip";
    s.zip = write_zip({{"mod.ini", blob(ini)}, {"shaders/sky.glsl", blob("two")}});
    s.interrupt = true;
    CHECK(refused([&] { s.install(); }));
    s.interrupt = false;
    auto next = s.stage();
    CHECK(next->destinations.front() == "blue-sky");
    s.job.cancel = true;
    CHECK(refused([&] { commit(s.job, s.data, *next); }));
    CHECK(read(dest / "shaders/sky.glsl") == "one");
    s.job.cancel = false;
    commit(s.job, s.data, *next);
    CHECK(read(dest / "shaders/sky.glsl") == "two");
    CHECK(read(dest / "mod.ini").find("priority = 9") != std::string::npos);
    CHECK(read(dest / "mod.ini").find("strength = 3") != std::string::npos);
    CHECK(read(s.root / "config.ini").find("blue-sky = off") != std::string::npos);
    CHECK(!fs::exists(s.mods / "renamed-v2"));
    CHECK(inventory(s.job, s.data, 26834, {s.mod()}).at(1).file == 6);
    CHECK(inventory(s.job, s.data, 26838, {s.mod()}).empty());
    auto stale = s.stage();
    std::ofstream(dest / "extra") << "mine";
    CHECK(refused([&] { commit(s.job, s.data, *stale); }));
    CHECK(!s.stage()->conflict.empty());
    CHECK(read(dest / "extra") == "mine");
}
TEST(gamebanana_launcher_first_external_update_remove_and_native_first) {
    Store s;
    auto external = s.mods / "Ocean Sky (2)";
    fs::create_directories(external / "shaders");
    std::ofstream(external / "mod.ini") << ini;
    std::ofstream(external / "shaders/sky.glsl") << "one";
    Vfs vfs(nullptr);
    vfs.scan_mods(s.mods.string(), nullptr);
    CHECK(vfs.mods().size() == 1);
    CHECK(vfs.mods().front().id == "Ocean Sky (2)");
    CHECK(vfs.mods().front().shaders.size() == 1);
    CHECK(s.stage()->conflict.find("externally") != std::string::npos);
    std::ofstream(external / "shaders/sky.glsl") << "external update";
    CHECK(refused([&] { s.install(); }));
    CHECK(read(external / "shaders/sky.glsl") == "external update");
    CHECK(!fs::exists(s.root / "gamebanana/26834/1.json"));
    fs::remove_all(external);
    s.install();
    fs::copy(s.mods / "blue-sky", external, fs::copy_options::recursive);
    CHECK(refused([&] { s.install(); }));
    fs::remove_all(s.mods / "blue-sky");
    CHECK(!s.stage()->conflict.empty());
    fs::remove_all(external);
    CHECK(inventory(s.job, s.data, 26834, {s.mod()}).empty());
}
TEST(gamebanana_failed_multi_mod_commit_restores_all) {
    Store s;
    s.zip = write_zip({{"a/mod.ini", blob(ini)}, {"b/mod.ini", blob(ini)}});
    s.install();
    auto next = s.stage();
    fs::remove_all(fs::path(next->staging) / "unpacked/b");
    CHECK(refused([&] { commit(s.job, s.data, *next); }));
    CHECK(read(s.mods / "a/mod.ini") == ini);
    CHECK(read(s.mods / "b/mod.ini") == ini);
}

TEST(gamebanana_menu_touch_pad_cancel_confirm_and_offline) {
    Store s;
    std::atomic<int> calls{0};
    bool offline = true;
    ModBrowser browser([&](const std::string& url, const Job&, const Sink& sink) -> Response {
        ++calls;
        if (offline) return {};
        if (url.find("Index?") != url.npos)
            sink(blob(listing(26834, url.back() - '0')));
        else if (url.ends_with("ProfilePage"))
            sink(blob(s.profile()));
        else
            sink(s.zip);
        return {200, {}};
    });
    auto settle = [&] {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (browser.busy() && std::chrono::steady_clock::now() < deadline) {
            browser.update({}, {}, .016);
            std::this_thread::yield();
        }
        CHECK(!browser.busy());
    };
    auto press = [&](PadButton button) {
        MenuInput m;
        PadState p{};
        p.buttons = u16(1u << unsigned(button));
        p.connected = true;
        m.update(p, .016);
        browser.update(m, {}, .016);
        settle();
    };
    CHECK(calls == 0);
    browser.open(26834, s.data, nullptr, nullptr, IniDocument{});
    settle();
    CHECK(calls == 1);
    offline = false;
    press(PadButton::Cross); // Retry
    CHECK(calls == 3);
    auto surface = SDL_CreateSurface(1024, 768, SDL_PIXELFORMAT_RGBA32);
    CHECK(surface);
    auto renderer = SDL_CreateSoftwareRenderer(surface);
    CHECK(renderer);
    {
        Ui ui(renderer, MenuTitle::TT);
        ui.set_layout(1024, 768, {0, 0, 1024, 768}, true);
        browser.draw(ui);
        MenuAction tap{MenuAction::Kind::Click};
        tap.finger = true;
        tap.x = 120;
        tap.y = 48 + 4 * 53 + 20;
        CHECK(browser.clickable(tap.x, tap.y));
        browser.update({}, {tap}, .016);
        settle();
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    CHECK(calls == 4);
    press(PadButton::Cross);
    press(PadButton::Cross); // Default is cancel
    CHECK(!fs::exists(s.mods / "blue-sky"));
    press(PadButton::Cross);
    press(PadButton::Right);
    press(PadButton::Cross);
    CHECK(read(s.mods / "blue-sky/shaders/sky.glsl") == "one");
    press(PadButton::Triangle);
    press(PadButton::Triangle);
    CHECK(!browser.active());
    CHECK(browser.scanned.size() == 1);
    CHECK(browser.scanned.front().id == "blue-sky");
}

TEST(gamebanana_staging_links_limits_and_concurrent_conflicts) {
    Store s;
    auto original = s.zip;
    size_t central = rd32(s.zip, s.zip.size() - 6);
    CHECK(rd32(s.zip, central) == 0x02014b50);
    s.zip[central + 5] = 3;
    wr32(s.zip, central + 38, 0120777u << 16);
    CHECK(refused([&] { s.stage(); }));
    s.zip = original;
    wr32(s.zip, central + 24, 0x40000000);
    CHECK(refused([&] { s.stage(); }));
    s.zip = original;
    auto p = s.stage();
    auto external = s.mods / "Arbitrary external name";
    fs::copy(fs::path(p->staging) / "unpacked/blue-sky", external, fs::copy_options::recursive);
    CHECK(refused([&] { commit(s.job, s.data, *p); }));
    CHECK(!fs::exists(s.mods / "blue-sky"));
    fs::remove_all(external);
    std::ofstream(fs::path(p->staging) / "unpacked/blue-sky/new-file") << "unreviewed";
    CHECK(refused([&] { commit(s.job, s.data, *p); }));
    s.install();
    std::ofstream(s.mods / "blue-sky/mod.ini", std::ios::app) << "# personal notes\n";
    CHECK(!s.stage()->conflict.empty());
#ifndef _WIN32
    fs::create_directory_symlink(s.root, s.mods / "blue-sky/link");
    CHECK(refused([&] { s.install(); }));
#endif
}
