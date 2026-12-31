// No network, user files, disc or launcher required.
#include "test_framework.h"
#include "app/mod_browser.h"
#include <thread>
#include "base/config.h"
#include "base/file.h"
#include "input/bindings.h"
#include "vfs/gamebanana_install.h"
#include "vfs/vfs.h"
#include <chrono>
#include <fstream>
#include <future>

#ifdef __MINGW32__
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#endif

using namespace gt3r;
using namespace gt3r::gb;
namespace {
namespace fs = std::filesystem;

void age_download_directory(const fs::path& dir) {
    constexpr auto age = std::chrono::hours(25);
#ifdef __MINGW32__
    // MinGW's last_write_time can read directory times but fails to set them.
    // Win32 needs FILE_FLAG_BACKUP_SEMANTICS to open a directory for this.
    HANDLE handle = CreateFileW(dir.c_str(), FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                nullptr, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, nullptr);
    CHECK(handle != INVALID_HANDLE_VALUE);
    if (handle == INVALID_HANDLE_VALUE) return;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const u64 ticks = (u64(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    const u64 earlier = ticks - std::chrono::duration_cast<std::chrono::seconds>(age).count() * 10'000'000ULL;
    const FILETIME modified{DWORD(earlier), DWORD(earlier >> 32)};
    CHECK(SetFileTime(handle, nullptr, nullptr, &modified));
    CloseHandle(handle);
#else
    fs::last_write_time(dir, fs::file_time_type::clock::now() - age);
#endif
    CHECK(fs::file_time_type::clock::now() - fs::last_write_time(dir) > std::chrono::hours(24));
}

Bytes blob(std::string_view text) {
    return {text.begin(), text.end()};
}
std::string read(const fs::path& p) {
    // Compare the exact bytes, including CRLF in an author's mod.ini on Windows.
    std::ifstream stream(p, std::ios::binary);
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
    auto fallback = organize_categories(catalog, {});
    CHECK(fallback.size() == 2);
    CHECK(fallback[1].count == 2 && fallback[1].name == "Shaders");
    auto matching = filter(catalog, Sort::Updated, "oCeAn", fallback[1].id);
    CHECK(matching.size() == 2 && matching.front().id == 2);
    CHECK(filter(catalog, Sort::Popular, "", 900).empty());
    CHECK(parse_page(26837, 1, listing(26838, 1)).mods.empty());
    auto rated = listing(26834, 1);
    rated.insert(rated.find("\"_sName\""), R"("_bHasContentRatings":true,)");
    CHECK(parse_page(26834, 1, rated).mods.empty());
    CHECK(refused([&] { parse_page(26834, 1, "<html>"); }));
    CHECK(refused([&] { parse_detail(26838, 1, submission("")); }));
    CHECK(refused([&] { parse_detail(26834, 2, submission("")); }));
    CHECK(!decode(blob("no picture")));
}
TEST(gamebanana_dynamic_categories_nested_empty_and_refresh) {
    Job job;
    int calls = 0;
    std::string path;
    Client c(26837, [&](auto& url, auto&, const Sink& sink) -> Response {
        path = url;
        ++calls;
        if (calls == 1)
            sink(blob(R"([
          {"_idRow":10,"_sName":"Cars","_nItemCount":0},
          {"_idRow":20,"_sName":"Shaders","_nItemCount":20,"_aChildren":[
              {"_idRow":21,"_sName":"Lighting","_aChildren":[{"_idRow":22,"_sName":"Night"}]}]},
          {"_idRow":30,"_sName":"Other","_idGameRow":26838},
          {"_idRow":40,"_sName":"Rated","_bHasContentRatings":true},
          {"_idRow":20,"_sName":"Duplicate"}])"));
        else
            sink(blob(R"([{"_idRow":50,"_sName":"Newly added"}])"));
        return {200, {}};
    });
    auto tree = c.categories(job);
    CHECK(path == "https://gamebanana.com/apiv11/Util/ModCategory/NestedStructure?_idGameRow=26837");
    CHECK(tree.size() == 4 && tree.back().depth == 2);
    CHECK(c.categories(job).size() == 4 && calls == 1);
    auto page = parse_page(26837, 1, R"({"_aMetadata":{"_nPerpage":50,"_nRecordCount":1},"_aRecords":[
        {"_sModelName":"Mod","_sName":"Twilight","_idRow":123,"_sInitialVisibility":"show",
         "_aGame":{"_idRow":26837},"_aSubmitter":{"_sName":"Anon"},
         "_aRootCategory":{"_sName":"Shaders","_sProfileUrl":"https://gamebanana.com/mods/cats/20"},
         "_aSubCategory":{"_sName":"Night","_sProfileUrl":"https://gamebanana.com/mods/cats/22"}}]})");
    CHECK(page.mods.size() == 1 && page.mods.front().root == 20 && page.mods.front().leaf == 22);
    auto categories = organize_categories(page.mods, tree);
    CHECK(categories.size() == 5 && categories[1].name == "Cars" && categories[1].count == 0);
    for (int id : {20, 21, 22})
        CHECK(filter(page.mods, Sort::New, "ANON", id).size() == 1);
    CHECK(categories[2].count == 1 && categories[3].count == 1 && categories[4].count == 1);
    CHECK(filter(page.mods, Sort::New, "", 10).empty());
    CHECK(filter(page.mods, Sort::New, "missing", 20).empty());
    auto refreshed = c.categories(job, true);
    CHECK(calls == 2 && refreshed.size() == 1 && refreshed[0].id == 50);
    CHECK(refused([&] { parse_categories(26837, "{}"); }));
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
    auto mod = s.mod();
    auto record = inventory(s.job, s.data, 26834, {mod}).at(1);
    auto edit = read_settings(s.job, s.data, 26834, mod, record, "blue-sky");
    CHECK(edit.fields.size() == 1 && !edit.source);
    edit.fields.front().value = "12";
    save_settings(s.job, s.data, 26834, mod, record, "blue-sky", edit);
    CHECK(inventory(s.job, s.data, 26834, {mod}).at(1).conflict.empty());
    CHECK(read(s.mods / "blue-sky/mod.ini") == "[mod]\npriority = 12\n");
    edit = read_settings(s.job, s.data, 26834, mod, record, "blue-sky");
    edit.reset();
    CHECK(edit.fields.front().value == "0");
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
    auto updated = ini;
    updated.replace(updated.find("strength = 1"), 12, "strength = 0.75");
    s.zip = write_zip({{"mod.ini", blob(updated)}, {"shaders/sky.glsl", blob("two")}});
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
    auto restore = read_mod_settings(s.mods.string(), "blue-sky");
    restore.reset();
    CHECK(restore.fields[0].value == "5" && restore.fields[1].value == "0.75");
    save_settings(s.job, s.data, 26834, s.mod(), inventory(s.job, s.data, 26834, {s.mod()}).at(1), "blue-sky", restore);
    CHECK(read(dest / "mod.ini").find("strength = 0.75") != std::string::npos);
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

const std::string controls = R"([setting.badges]
type = toggle
label = Show badges
default = on
description = Display badges on the doors.

[setting.paint]
type = choice
options = Classic, Neon, Silver
default = Classic

[setting.parts]
type = choice
options = Stripes, Lights, Numbers
default = Stripes

[setting.bloom]
type = slider
min = 0
max = 2
step = 0.25
default = 0.75
shader = glowAmount

[settings.requires]
files/logo.bin = badges:on
cars/road.ini = paint:Classic
courses/night.ini = parts:Lights
events/extra.ini = parts:Lights
)";

TEST(mod_settings_custom_options_control_content) {
    Store s;
    const auto dir = s.mods / "Local";
    for (auto name : {"files", "cars", "events", "courses"})
        fs::create_directories(dir / name);
    for (auto file : {"files/logo.bin", "cars/road.ini", "courses/night.ini", "events/extra.ini"})
        std::ofstream(dir / file) << "test";
    std::ofstream(dir / "mod.ini", std::ios::binary) << ini << controls;
    auto open = [&] { return read_mod_settings(s.mods.string(), "Local"); };
    auto edit = open();
    CHECK(edit.fields.size() == 6);
    CHECK(edit.fields[2].label == "Show badges" && edit.fields[2].note == "Display badges on the doors.");
    auto scan = [&] { return Vfs::discover_mods(s.mods.string(), nullptr, "", "", true).front(); };
    auto before = scan();
    CHECK(before.settings.at("paint") == "Classic" && before.files.size() == 1 && before.cars.size() == 1);
    CHECK(before.courses.empty() && before.events.empty());
    edit.fields[2].value = "off";
    edit.fields[3].value = "Silver";
    edit.fields[4].value = "Lights";
    edit.fields[5].slide(.64);
    CHECK(edit.fields[5].value == "1.25" && !edit.fields[5].valid("1.28"));
    save_mod_settings(s.mods.string(), "Local", edit, s.job.cancel);
    auto after = scan();
    CHECK(after.settings.at("badges") == "off" && after.settings.at("paint") == "Silver");
    CHECK(after.files.empty() && after.cars.empty() && after.courses.size() == 1 && after.events.size() == 1);
    CHECK(after.shader_params.size() == 2 && after.shader_params[1].first == "glowAmount" &&
          after.shader_params[1].second == 1.25f);
    edit = open();
    CHECK(edit.fields[4].value == "Lights");
    CHECK(!edit.fields[4].valid("Lights, Numbers") && !edit.fields[4].valid("Lights, Missing"));
    CHECK(!edit.fields[3].valid("Other") && !edit.fields[2].valid("on\n[mod]"));
    edit.reset();
    save_mod_settings(s.mods.string(), "Local", edit, s.job.cancel);
    auto reset = scan();
    CHECK(reset.settings == before.settings && reset.shader_params == before.shader_params && reset.files == before.files);
    CHECK(read(dir / "mod.ini").find("default = 0.75") != std::string::npos);
}

TEST(mod_settings_invalid_schema_and_injection) {
    for (auto prop :
         {"type = command\ndefault = on", "type = toggle\ndefault = yes", "type = choice\noptions = A, A\ndefault = A",
          "type = choice\noptions = A, B\ndefault = C", "type = slider\nmin = 0\nmax = 1\nstep = 0\ndefault = 0",
          "type = slider\nmin = 0\nmax = 1\nstep = 0.1\ndefault = nan", "type = toggle\ndefault = on\nvalue = off\nvalue = on",
          "type = toggle\ndefault = on\nsound = turbine2", "type = slider\nmin = 0\nmax = 101\ndefault = 0\nsound = cursor",
          "type = toggle\ndefault = on\nshader = strength"}) {
        CHECK(refused([&] { mod_options(IniDocument::parse(ini + "[setting.a]\n" + prop)); }));
    }
    std::string many;
    for (int i = 0; i < 64; ++i)
        many += "[setting.a" + std::to_string(i) + "]\ntype=toggle\ndefault=on\n";
    CHECK(mod_options(IniDocument::parse(many)).size() == 64);
    many += "[setting.extra]\ntype=toggle\ndefault=on\n";
    CHECK(refused([&] { mod_options(IniDocument::parse(many)); }));
}

TEST(gamebanana_custom_settings_survive_compatible_updates) {
    Store s;
    auto package = [&](std::string text) {
        s.zip = write_zip({{"mod.ini", blob(ini + text)}, {"files/logo.bin", blob("test")}});
    };
    package(controls);
    s.install();
    auto mod = s.mod();
    auto receipt = inventory(s.job, s.data, 26834, {mod}).at(1);
    auto edit = read_settings(s.job, s.data, 26834, mod, receipt, "blue-sky");
    edit.fields[4].value = "Lights";
    edit.fields[5].value = "1.25";
    save_settings(s.job, s.data, 26834, mod, receipt, "blue-sky", edit);
    CHECK(inventory(s.job, s.data, 26834, {mod}).at(1).conflict.empty());
    auto update = controls;
    update.insert(update.find("setting.bloom") + 7, "s"); // new package uses the canonical spelling
    update.replace(update.find("0.75"), 4, "0.5");
    s.id = 6;
    package(update);
    s.install();
    auto file = s.mods / "blue-sky/mod.ini";
    auto good = read(file);
    edit = read_mod_settings(s.mods.string(), "blue-sky");
    CHECK(edit.fields[4].value == "Lights" && edit.fields[5].value == "1.25" && edit.fields[5].default_value == "0.5");
    update.replace(update.find("Lights"), 6, "Extras");
    package(update);
    s.id = 7;
    CHECK(refused([&] { s.install(); }));
    CHECK(read(file) == good && inventory(s.job, s.data, 26834, {mod}).at(1).file == 6);
    std::ofstream(file, std::ios::app) << "\n[setting.extra]\ntype = toggle\ndefault = on\n";
    CHECK(!inventory(s.job, s.data, 26834, {mod}).at(1).conflict.empty());
}

TEST(mod_settings_offline_editor_for_external_folders) {
    Store s;
    const std::string folder = "Shader Pack (2)";
    auto dir = s.mods / folder;
    fs::create_directories(dir);
    std::ofstream(dir / "mod.ini", std::ios::binary) << ini;
    fs::create_directories(s.mods / "Other");
    std::ofstream(s.mods / "Other/mod.ini", std::ios::binary) << ini;
    IniDocument cfg;
    Vfs vfs(nullptr);
    vfs.scan_mods(s.mods.string(), &cfg);
    auto selected = [&]() -> const ModInfo& {
        for (auto& m : vfs.mods())
            if (m.id == folder) return m;
        throw FormatError("Test mod missing.");
    };
    ModSettingsEditor editor;
    int writes = 0, scans = 0;
    ModSettingsEditor::Host host{[&](auto* mods) {
                                     ++scans;
                                     vfs.apply_mods(std::move(*mods));
                                 },
                                 [&](const std::string& id, bool on) {
                                     ++writes;
                                     cfg.set(vfs.mods_section(), id, on ? "on" : "off");
                                     vfs.set_mod_enabled(id, on);
                                 }};
    auto settle = [&] {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (editor.busy() && std::chrono::steady_clock::now() < deadline) {
            editor.update({}, {}, .016);
            std::this_thread::yield();
        }
        CHECK(!editor.busy());
    };
    auto open = [&](const ModInfo& mod) {
        editor.open(nullptr, s.mods.string(), vfs, cfg, mod, host);
        settle();
    };
    auto press = [&](PadButton key) {
        CHECK(editor.active());
        MenuInput m;
        PadState p{};
        p.buttons = u16(1u << unsigned(key));
        p.connected = true;
        m.update(p, .016);
        editor.update(m, {}, .016);
        settle();
    };
    const auto keys = make_preset("keyboard");
    auto key = [&](SDL_Scancode code) {
        for (const auto& binding : keys.bindings)
            if (binding.source.kind == InputSource::Kind::Key && binding.source.code == code &&
                binding.target.kind == PadTarget::Kind::Button)
                return press(binding.target.button);
        CHECK(false);
    };
    ModInfo incompatible = selected();
    incompatible.for_disc = false;
    open(incompatible);
    CHECK(!editor.active());
    open(selected());
    press(PadButton::Cross);
    press(PadButton::Down);
    press(PadButton::Left);
    press(PadButton::Triangle);
    CHECK(!editor.active() && read(dir / "mod.ini") == ini && !writes && !scans);
    open(selected());
    press(PadButton::Cross);
    press(PadButton::Down);
    key(SDL_SCANCODE_LEFT);
    press(PadButton::Down);
    key(SDL_SCANCODE_RIGHT);
    press(PadButton::Start);
    CHECK(!editor.active() && writes == 1 && scans == 1 && !selected().enabled);
    CHECK(cfg.get(vfs.mods_section(), folder) == "off");
    CHECK(selected().priority == 4 && selected().shader_params.front().second == 1.05f);
    auto saved = read(dir / "mod.ini");
    open(selected());
    press(PadButton::Down);
    press(PadButton::L2); // Discard a single reset.
    press(PadButton::Triangle);
    CHECK(read(dir / "mod.ini") == saved && scans == 1);
    open(selected());
    press(PadButton::L2); // Status has no numeric default.
    press(PadButton::Down);
    key(SDL_SCANCODE_Z); // Reset priority only, then adjust another field.
    press(PadButton::Down);
    press(PadButton::Right);
    press(PadButton::Down);
    press(PadButton::L2); // Save is not a field.
    press(PadButton::Start);
    CHECK(!editor.active() && !selected().enabled && writes == 1 && scans == 2);
    CHECK(selected().priority == 5 && selected().shader_params.front().second == 1.1f);
    saved = read(dir / "mod.ini");
    open(selected());
    press(PadButton::Square);
    press(PadButton::Start); // Save must not bypass confirmation.
    CHECK(editor.active() && scans == 2);
    press(PadButton::Cross); // Cancel is initially selected.
    CHECK(editor.active());
    press(PadButton::Square);
    press(PadButton::Triangle); // Back only dismisses the question.
    CHECK(editor.active());
    press(PadButton::Triangle);
    CHECK(!editor.active() && read(dir / "mod.ini") == saved && scans == 2);
    open(selected());
    press(PadButton::Square);
    press(PadButton::Right);
    press(PadButton::Cross);
    CHECK(editor.active() && read(dir / "mod.ini") == saved);
    press(PadButton::Start);
    CHECK(!editor.active() && !selected().enabled && writes == 1 && scans == 3);
    CHECK(read(dir / "mod.ini") == ini && selected().priority == 5 && selected().shader_params.front().second == 1);
    CHECK(read(s.mods / "Other/mod.ini") == ini);
    CHECK(!fs::exists(s.root / "gamebanana"));
    open(selected());
    press(PadButton::Cross);
    std::ofstream(dir / "mod.ini", std::ios::binary) << saved;
    press(PadButton::Start);
    CHECK(editor.active() && writes == 1 && scans == 3 && read(dir / "mod.ini") == saved);
    press(PadButton::Triangle);
    CHECK(!fs::exists(s.root / "gamebanana"));
    std::ofstream(dir / "mod.ini", std::ios::binary) << ini << controls;
    open(selected());
    for (int i = 0; i < 3; ++i)
        press(PadButton::Down);
    press(PadButton::Cross); // Badges off
    press(PadButton::Down);
    press(PadButton::Cross);
    press(PadButton::Down);
    press(PadButton::Cross); // Neon
    press(PadButton::Down);
    press(PadButton::Cross);
    press(PadButton::Down); // Cancel without changing the dropdown.
    press(PadButton::Triangle);
    press(PadButton::Cross);
    press(PadButton::Down);
    press(PadButton::Cross); // Add lights
    press(PadButton::Down);
    press(PadButton::Right);
    press(PadButton::Square);
    press(PadButton::Cross); // Cancel all-reset without discarding the draft.
    press(PadButton::Start);
    CHECK(!editor.active() && selected().settings.at("badges") == "off");
    CHECK(selected().settings.at("paint") == "Neon" && selected().settings.at("parts") == "Lights");
    CHECK(selected().settings.at("bloom") == "1");
}

TEST(gamebanana_lua_settings_do_not_grant_permissions) {
    Store s;
    const std::string manifest = "[extension]\napi=1\ntype=hud\n[settings.style]\ntype=choice\noptions=Warm,Cool\ndefault=Warm\n";
    const std::string script = "function on_hud(f) draw.text(1,2,settings.style) end";
    auto package = [&](const std::string& source) {
        s.zip = write_zip({{"mod.ini", blob(manifest)}, {"main.lua", blob(source)}, {"files/data", blob("pack")}});
        s.install();
    };
    package(script);
    IniDocument cfg;
    Vfs vfs(nullptr);
    overlay::Host lua;
    auto load = [&] {
        vfs.scan_mods(s.mods.string(), &cfg);
        lua.reload(&vfs, cfg);
    };
    load();
    const std::string id = "blue-sky";
    auto active = [&] { return lua.active(overlay::Hook::Hud); };
    CHECK(lua.find(id) && !active());
    if (!lua.find(id)) return;
    const auto mod = s.mod();
    const auto record = inventory(s.job, s.data, 26834, {mod}).at(1);
    ModSettingsEditor editor;
    ModSettingsEditor::Host host{
        [&](auto* mods) {
            vfs.apply_mods(std::move(*mods));
            lua.reload(&vfs, cfg);
        },
        [&](const auto&, bool) { CHECK(false); }, &lua,
        [&](const auto& ext, bool on) { ext.allow(cfg, on); }};
    auto settle = [&] {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (editor.busy() && std::chrono::steady_clock::now() < deadline) {
            editor.update({}, {}, .016);
            std::this_thread::yield();
        }
        CHECK(!editor.busy());
    };
    auto open = [&] {
        editor.open(nullptr, s.mods.string(), vfs, cfg, vfs.mods().front(), host,
                    {[&] { return read_settings(s.job, s.data, 26834, mod, record, id); },
                     [&](const auto& edit) { save_settings(s.job, s.data, 26834, mod, record, id, edit); }, [] {}});
        settle();
    };
    auto press = [&](PadButton button) {
        MenuInput m;
        PadState p{};
        p.connected = true;
        p.buttons = u16(1u << unsigned(button));
        m.update(p, .016);
        editor.update(m, {}, .016);
        settle();
    };
    open();
    press(PadButton::Down); // Script access is separate from mixed pack status.
    press(PadButton::Cross);
    press(PadButton::Triangle);
    CHECK(!active());
    open();
    for (int i = 0; i < 3; ++i) press(PadButton::Down);
    press(PadButton::Right);
    press(PadButton::Start);
    CHECK(!active() && vfs.mods().front().settings.at("style") == "Cool");
    open();
    press(PadButton::Down);
    press(PadButton::Cross);
    press(PadButton::Start);
    auto commands = lua.draw(overlay::Hud{});
    CHECK(active() && commands.size() == 1 && commands.front().text == "Cool");
    open();
    press(PadButton::Square);
    press(PadButton::Right);
    press(PadButton::Cross);
    press(PadButton::Start);
    commands = lua.draw(overlay::Hud{});
    CHECK(active() && commands.size() == 1 && commands.front().text == "Warm");
    s.id = 6;
    package(script + " -- changed");
    load();
    CHECK(lua.find(id) && !lua.find(id)->approved && !active());
}

TEST(mod_settings_defaults_follow_manifest_and_profile) {
    Store a;
    const auto other = a.root / "other" / "mods";
    const std::string folder = "Shader Pack (2)";
    const auto file = a.mods / folder / "mod.ini";
    fs::create_directories(a.mods / folder);
    fs::create_directories(other / folder);
    std::ofstream(file, std::ios::binary) << ini;
    auto open = [&] { return read_mod_settings(a.mods.string(), folder); };
    auto edit = open();
    edit.fields[1].value = "1.00";
    CHECK(edit.fields[1].at_default());
    edit.fields[1].value = "1.05";
    CHECK(!edit.fields[1].at_default());
    edit.fields[1].value = "1";
    edit.fields[0].value = "8";
    save_mod_settings(a.mods.string(), folder, edit, a.job.cancel);
    edit = open();
    edit.fields[1].value = "0.25";
    save_mod_settings(a.mods.string(), folder, edit, a.job.cancel);
    fs::copy_file(file, other / folder / "mod.ini");
    auto copy = read_mod_settings(other.string(), folder);
    copy.reset();
    CHECK(copy.fields[0].value == "8" && copy.fields[1].value == "0.25");
    // An interrupted install must put the previous defaults back, even when
    // preserving player settings would produce a byte-identical manifest.
    {
        auto incoming = package_mod_settings(a.mods.string(), folder);
        ModDefaultsChange change(a.mods.string(), folder, a.root.string(), incoming, *incoming.source);
        change.apply();
        CHECK(open().fields[0].default_value == "8");
    }
    edit = open();
    edit.reset();
    CHECK(edit.fields[0].value == "5" && edit.fields[1].value == "1");
    std::ofstream(file, std::ios::binary) << *edit.source << "newParam = 30\n";
    CHECK(refused([&] { save_mod_settings(a.mods.string(), folder, edit, a.job.cancel); }));
    edit = open();
    edit.reset();
    CHECK(edit.fields[0].value == "8" && edit.fields[1].value == "0.25" && edit.fields[2].value == "30");
}

TEST(mod_settings_local_path_and_removal_guards) {
    Store s;
    const auto mods = s.mods.string();
    auto dir = s.mods / "Soft glow";
    fs::create_directories(dir);
    auto edit = read_mod_settings(mods, "Soft glow");
    CHECK(edit.fields.size() == 1);
    edit.fields.front().value = "20";
    std::atomic<bool> cancel{false};
    for (auto bad : {"", ".", "..", "../outside", "a/b", "a\\b"})
        CHECK(refused([&] { save_mod_settings(mods, bad, edit, cancel); }));
    fs::remove_all(dir);
    CHECK(refused([&] { save_mod_settings(mods, "Soft glow", edit, cancel); }));
    CHECK(!fs::exists(dir));
    fs::create_directory(dir);
    std::ofstream(s.root / "outside") << "untouched";
    std::error_code ec;
    fs::create_symlink(s.root / "outside", dir / "mod.ini", ec);
    if (!ec) {
        CHECK(refused([&] { read_mod_settings(mods, "Soft glow"); }));
        CHECK(refused([&] { save_mod_settings(mods, "Soft glow", edit, cancel); }));
        CHECK(read(s.root / "outside") == "untouched");
    }
}

TEST(gamebanana_settings_preserve_comments_and_refuse_external_changes) {
    Store s;
    const std::string source =
        "; author's notes\r\n[shader.parameters]\r\nfogEnd = 240  ; metres\r\nstrength = 0.75\r\n[mod]\r\nname = Sky\r\n";
    s.zip = write_zip({{"mod.ini", blob(source)}, {"shaders/sky.glsl", blob("a")}});
    s.install();
    auto mod = s.mod();
    auto record = inventory(s.job, s.data, 26834, {mod}).at(1);
    const auto file = s.mods / "blue-sky/mod.ini";
    auto open = [&] { return read_settings(s.job, s.data, 26834, mod, record, "blue-sky"); };
    auto edit = open();
    CHECK(edit.fields.size() == 3);
    CHECK(edit.fields[1].note == "metres");
    auto save = [&] { save_settings(s.job, s.data, 26834, mod, record, "blue-sky", edit); };
    CHECK(refused([&] { read_settings(s.job, s.data, 26838, mod, record, "blue-sky"); }));
    CHECK(refused([&] { read_settings(s.job, s.data, 26834, mod, record, "unknown"); }));
    CHECK(!edit.fields[0].valid("1.5") && !edit.fields[0].valid("2147483648"));
    for (auto bad : {"nan", "inf", "1e90", "1\n[mod]", "3x", ""}) {
        edit.fields[2].value = bad;
        CHECK(refused(save));
    }
    CHECK(edit.fields[2].valid("-0.003"));
    edit.fields[0].value = "9";
    edit.fields[1].value = "1000";
    edit.fields[2].value = "1";
    s.job.cancel = true;
    CHECK(refused(save));
    s.job.cancel = false;
    CHECK(read(file) == source);
    save();
    const std::string expected = "; author's notes\r\n[shader.parameters]\r\nfogEnd = 1000  ; metres\r\nstrength = "
                                 "1\r\n[mod]\r\npriority = 9\r\nname = Sky\r\n";
    CHECK(read(file) == expected);
    CHECK(refused(save));
    edit = open();
    edit.fields[1].value = "25";
    std::ofstream(file, std::ios::binary) << source;
    CHECK(refused(save));
    CHECK(read(file) == source);
    edit = open();
    edit.fields[1].value = "8";
    std::ofstream(s.mods / "blue-sky/shaders/sky.glsl") << "local edit";
    CHECK(refused(save));
    CHECK(read(file) == source);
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
        else if (url.find("NestedStructure") != url.npos)
            sink(blob(R"([{"_idRow":1,"_sName":"Empty"},{"_idRow":2,"_sName":"Shaders"}])"));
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
    Vfs vfs(nullptr);
    IniDocument cfg;
    int toggles = 0;
    ModBrowser::Host host{[&](auto* mods) { vfs.apply_mods(std::move(*mods)); },
                          [&](const std::string& id, bool on) {
                              ++toggles;
                              cfg.set(vfs.mods_section(), id, on ? "on" : "off");
                              vfs.set_mod_enabled(id, on);
                          }};
    browser.open(26834, s.data, nullptr, &vfs, cfg, host);
    settle();
    CHECK(calls == 1);
    offline = false;
    press(PadButton::Cross); // Retry
    CHECK(calls == 4);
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
        tap.y = 48 + 56 + 33 + 48 + 20; // empty category
        CHECK(browser.clickable(tap.x, tap.y));
        browser.update({}, {tap}, .016);
        browser.draw(ui);
        CHECK(!browser.clickable(400, 225));
        press(PadButton::Down);
        press(PadButton::Cross);
        browser.draw(ui);
        CHECK(browser.clickable(400, 225));
        press(PadButton::Right);
        // A launcher install made since the catalog opened is detected on the detail page.
        const auto external = s.mods / "Ocean Sky (2)";
        fs::create_directories(external);
        std::ofstream(external / "mod.ini", std::ios::binary) << ini;
        tap.x = 400;
        tap.y = 225;
        CHECK(browser.clickable(tap.x, tap.y));
        browser.update({}, {tap}, .016);
        settle();
        CHECK(calls == 5);
        press(PadButton::Down); // From the submission link to the ZIP
        press(PadButton::Cross);
        CHECK(calls == 5 && read(external / "mod.ini") == ini);
        press(PadButton::Triangle);
        fs::remove_all(external);
        press(PadButton::Cross); // Reopen after removal and allow downloading again.
    }
    CHECK(calls == 5); // The profile is cached, the local inventory is refreshed.
    press(PadButton::Cross);
    press(PadButton::Cross); // Default is cancel
    CHECK(!fs::exists(s.mods / "blue-sky"));
    press(PadButton::Cross);
    press(PadButton::Right);
    press(PadButton::Cross);
    CHECK(read(s.mods / "blue-sky/shaders/sky.glsl") == "one");
    CHECK(vfs.mods().size() == 1 && vfs.mods().front().enabled);
    if (vfs.mods().empty()) {
        SDL_DestroyRenderer(renderer);
        SDL_DestroySurface(surface);
        return;
    }
    const int before = calls.load();
    offline = true;
    press(PadButton::Cross); // Open settings. Selection must never toggle by itself.
    CHECK(toggles == 0);
    press(PadButton::Cross);
    press(PadButton::Down);
    press(PadButton::Right);
    press(PadButton::Triangle); // Cancel all changes
    CHECK(toggles == 0 && read(s.mods / "blue-sky/mod.ini") == ini);
    press(PadButton::Cross);
    press(PadButton::Cross);
    press(PadButton::Down);
    press(PadButton::Right);
    press(PadButton::Down);
    press(PadButton::Right);
    press(PadButton::Start);
    CHECK(vfs.mods().front().priority == 6);
    CHECK(vfs.mods().front().shader_params.front().second == 1.05f);
    CHECK(toggles == 1 && !vfs.mods().front().enabled);
    CHECK(cfg.get(vfs.mods_section(), "blue-sky") == "off");
    CHECK(!cfg.get("mods", "blue-sky"));
    press(PadButton::Triangle);
    press(PadButton::L2); // Shortcut opens the editor, Back stays on the selected card.
    {
        Ui ui(renderer, MenuTitle::TT);
        ui.set_layout(1024, 768, {0, 0, 1024, 768}, true);
        auto tap = [&](float x, float y) {
            browser.draw(ui);
            MenuAction click{MenuAction::Kind::Click};
            click.finger = true;
            click.x = x;
            click.y = y;
            CHECK(browser.clickable(x, y));
            browser.update({}, {click}, .016);
        };
        // The two rightmost touch targets are always minus and plus, even on changed rows.
        tap(550, 125);
        tap(510, 180);
        tap(510, 180);
        press(PadButton::Start);
        CHECK(vfs.mods().front().priority == 7 && vfs.mods().front().shader_params.front().second == .95f);
        press(PadButton::L2);
        tap(550, 125);
        tap(320, 180); // Exact entry for strength while priority is selected.
        tap(550, 475); // Default on the setting keyboard.
        CHECK(vfs.mods().front().shader_params.front().second == .95f);
        press(PadButton::Start);
        CHECK(vfs.mods().front().priority == 8 && vfs.mods().front().shader_params.front().second == 1);
        CHECK(!vfs.mods().front().enabled && toggles == 1);
    }
    press(PadButton::L2);
    {
        Ui ui(renderer, MenuTitle::TT);
        ui.set_layout(1024, 768, {0, 0, 1024, 768}, true);
        auto tap = [&](float x, float y) {
            browser.draw(ui);
            CHECK(browser.clickable(x, y));
            MenuAction a{MenuAction::Kind::Click};
            a.finger = true;
            a.x = x;
            a.y = y;
            browser.update({}, {a}, .016);
        };
        tap(100, 740);
        tap(400, 430); // Cancel
        tap(100, 740);
        tap(620, 430); // Confirm
        CHECK(vfs.mods().front().priority == 8);
    }
    press(PadButton::Start);
    CHECK(!vfs.mods().front().enabled && read(s.mods / "blue-sky/mod.ini") == ini);
    press(PadButton::L2);
    press(PadButton::Triangle);
    CHECK(browser.active() && toggles == 1);
    press(PadButton::R2); // Shortcut on the selected card
    CHECK(toggles == 2 && vfs.mods().front().enabled);
    {
        Ui ui(renderer, MenuTitle::TT);
        ui.set_layout(1024, 768, {0, 0, 1024, 768}, true);
        browser.draw(ui);
        MenuAction tap{MenuAction::Kind::Click};
        tap.finger = true;
        tap.x = 550;
        tap.y = 345;
        browser.update({}, {tap}, .016);
        settle();
        CHECK(toggles == 2 && vfs.mods().front().enabled);
        browser.draw(ui);
        tap.x = 100;
        tap.y = 70;
        browser.update({}, {tap}, .016);
        press(PadButton::Start);
        CHECK(toggles == 3 && !vfs.mods().front().enabled);
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
    CHECK(calls == before);
    press(PadButton::Triangle);
    CHECK(!browser.active());
    CHECK(browser.scanned.size() == 1);
    CHECK(browser.scanned.front().id == "blue-sky" && !browser.scanned.front().enabled);
    // Changing a payload or removing it while a card is visible invalidates its shortcut.
    offline = false;
    for (bool remove : {false, true}) {
        browser.open(26834, s.data, nullptr, &vfs, cfg, host);
        settle();
        if (remove)
            fs::remove_all(s.mods / "blue-sky");
        else
            std::ofstream(s.mods / "blue-sky/shaders/sky.glsl") << "local edits";
        press(PadButton::R2);
        CHECK(toggles == 3);
        press(PadButton::Triangle);
        CHECK(!browser.active());
        if (!remove) std::ofstream(s.mods / "blue-sky/shaders/sky.glsl") << "one";
    }
    // Same display name, separate folders. No bulk shortcut or change on an incompatible disc.
    s.zip = write_zip({{"a/mod.ini", blob(ini)}, {"b/mod.ini", blob("[mod]\nname = Blue Sky\ndiscs = other\n")}});
    s.install();
    vfs.scan_mods(s.mods.string(), &cfg);
    browser.open(26834, s.data, nullptr, &vfs, cfg, host);
    settle();
    press(PadButton::R2);
    CHECK(toggles == 3);
    press(PadButton::Cross);
    press(PadButton::Cross);
    press(PadButton::Cross);
    press(PadButton::Start);
    CHECK(toggles == 4 && cfg.get(vfs.mods_section(), "a") == "off");
    press(PadButton::Down);
    press(PadButton::Cross);
    CHECK(toggles == 4 && !cfg.get(vfs.mods_section(), "b"));
}

TEST(gamebanana_retry_while_cancelled_preview_is_removed) {
    Store s;
    auto preview = s.stage();
    auto cache = fs::path(preview->staging).parent_path();
    const auto stale = cache / "gb-interrupted", backup = cache / "gb-recovery";
    fs::create_directory(stale);
    fs::create_directories(backup / "old-blue-sky");
    age_download_directory(stale);
    age_download_directory(backup);
    for (int i = 0; i < 8; ++i) {
        auto cancelled = std::async(std::launch::async, [old = std::move(preview)]() mutable { old.reset(); });
        preview = s.stage();
        cancelled.get();
    }
    CHECK(!fs::exists(stale));
    CHECK(fs::is_directory(backup / "old-blue-sky"));
    commit(s.job, s.data, *preview);
    CHECK(read(s.mods / "blue-sky/shaders/sky.glsl") == "one");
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

TEST(gamebanana_grid_navigation_paging_and_category_fallback) {
    Store s;
    std::string selected;
    int refreshes = 0;
    ModBrowser browser([&](const std::string& url, const Job&, const Sink& sink) -> Response {
        if (url.find("Index?") != url.npos) {
            std::string page = R"({"_aMetadata":{"_nPerpage":50,"_nRecordCount":10},"_aRecords":[)";
            for (int i = 1; i <= 10; ++i)
                page += (i == 1 ? "{" : ",{") + entry(26834, i) + "}";
            sink(blob(page + "]}"));
        } else if (url.find("NestedStructure") != url.npos) {
            if (++refreshes == 1) return {503, {}};
            sink(blob(R"([{"_idRow":51,"_sName":"Shaders"},{"_idRow":52,"_sName":"Added later"}])"));
        } else {
            selected = url;
            auto end = url.rfind('/');
            int id = std::stoi(url.substr(url.rfind('/', end - 1) + 1));
            sink(blob("{" + entry(26834, id) + "}"));
        }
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
        p.connected = true;
        p.buttons = u16(1u << unsigned(button));
        m.update(p, .016);
        browser.update(m, {}, .016);
        settle();
    };
    browser.open(26834, s.data, nullptr, nullptr, IniDocument{});
    settle();
    auto surface = SDL_CreateSurface(1024, 768, SDL_PIXELFORMAT_RGBA32);
    CHECK(surface);
    auto renderer = SDL_CreateSoftwareRenderer(surface);
    CHECK(renderer);
    {
        Ui ui(renderer, MenuTitle::GT4);
        ui.set_layout(1024, 768, {0, 0, 1024, 768}, false);
        browser.draw(ui);
        press(PadButton::Right);
        press(PadButton::Down);
        press(PadButton::Cross);
        CHECK(selected.ends_with("/5/ProfilePage"));
        press(PadButton::Triangle);
        press(PadButton::R1);
        browser.draw(ui);
        press(PadButton::Cross);
        CHECK(selected.ends_with("/9/ProfilePage"));
        press(PadButton::Triangle);
        press(PadButton::L1);
        browser.draw(ui);
        press(PadButton::Up);
        for (int i = 0; i < 3; ++i)
            press(PadButton::Right);
        press(PadButton::Cross);
        CHECK(refreshes == 2);
        ui.set_layout(768, 480, {0, 0, 768, 480}, true);
        browser.draw(ui);
        MenuAction tap{MenuAction::Kind::Click};
        tap.finger = true;
        tap.x = 83;
        tap.y = 48 + 56 + 33 + 2 * 48 + 16;
        CHECK(browser.clickable(tap.x, tap.y));
        browser.update({}, {tap}, .016);
        browser.draw(ui);
        CHECK(!browser.clickable(375, 198));
        press(PadButton::Up);
        press(PadButton::Right);
        browser.draw(ui);
        tap.x = 610;
        tap.y = 185;
        browser.update({}, {tap}, .016);
        settle();
        CHECK(selected.ends_with("/2/ProfilePage"));
    }
    SDL_DestroyRenderer(renderer);
    SDL_DestroySurface(surface);
}

TEST(gamebanana_online_source_and_staging) {
    Store s;
    CHECK(sources(s.data, 26834).empty());
    s.install();
    const auto receipts = sources(s.data, 26834);
    CHECK(receipts.size() == 1 && sources(s.data, 26837).empty());
    if (receipts.empty()) return;
    const auto [folder, source] = *receipts.begin();
    CHECK(source.submission == 1 && source.file == 5);
    const auto before = read(s.mods / folder / "mod.ini");
    fs::path temp;
    {
        const auto before_calls = s.calls;
        auto preview = stage_package(s.job, s.client, s.data, 26834, source);
        CHECK(s.calls == before_calls + 4); // one profile, /dl, files and filecache
        temp = preview->staging;
        CHECK(read(temp / "unpacked" / folder / "shaders/sky.glsl") == "one");
    }
    CHECK(!fs::exists(temp) && read(s.mods / folder / "mod.ini") == before);
    ++s.id;
    CHECK(refused([&] { stage_package(s.job, s.client, s.data, 26834, source); }));
    CHECK(refused([&] { stage_package(s.job, s.client, s.data, 26837, {1, s.id}); }));
    std::ofstream(s.root / "gamebanana/26834/1.json") << "broken";
    CHECK(sources(s.data, 26834).empty());
}
