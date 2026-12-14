// The file windows' choice between SDL's and the game's own browser (platform/file_window.h).

#include "test_framework.h"

#include "platform/file_window.h"

using namespace gt3r::platform;

TEST(file_window_filter_extensions) {
    const SDL_DialogFileFilter discs[] = {{"PS2 disc images", "iso;CHD"}, {"All files", "*"}};
    const std::vector<std::string> ext = filter_extensions(discs, 2);
    CHECK(ext.size() == 2);
    CHECK(ext[0] == "iso");
    CHECK(ext[1] == "chd");
    const SDL_DialogFileFilter any[] = {{"All files", "*"}};
    CHECK(filter_extensions(any, 1).empty());
    CHECK(filter_extensions(nullptr, 0).empty());
}

TEST(file_window_game_browser_first) {
    FileWindowRequest seen;
    int shown = 0;
    set_game_file_browser([&](FileWindowRequest request, FileWindowAnswer answer) {
        seen = std::move(request), ++shown;
        answer("/media/card/disc.iso", "");
    });
    set_game_file_browser_first(true);
    FileWindowRequest request;
    request.kind = FileWindowRequest::Kind::SaveFile, request.name = "export.zip", request.title = "Export";
    std::string path, error = "unset";
    show_file_window(nullptr, request, nullptr, 0, [&](std::string p, std::string e) { path = std::move(p), error = std::move(e); });
    set_game_file_browser_first(false);
    set_game_file_browser(nullptr);
    CHECK(shown == 1);
    CHECK(seen.kind == FileWindowRequest::Kind::SaveFile);
    CHECK(seen.name == "export.zip");
    CHECK(seen.title == "Export");
    CHECK(path == "/media/card/disc.iso");
    CHECK(error.empty());
}

TEST(file_window_browse_paths) {
    CHECK(browse_matches("Disc.ISO", {"iso", "chd"}));
    CHECK(!browse_matches("notes.txt", {"iso", "chd"}));
    CHECK(!browse_matches("README", {"iso"}));
    CHECK(browse_matches("anything", {}));
    CHECK(browse_size_text(5314478080ull) == "4.9 GB");
    CHECK(browse_size_text(3ull << 20) == "3 MB");
#if defined(_WIN32)
    CHECK(browse_parent("C:\\Games\\GT3\\") == "C:\\Games\\");
    CHECK(browse_parent("C:\\Games") == "C:\\");
    CHECK(browse_parent("C:\\").empty());
    CHECK(browse_parent("D:/isos/") == "D:/");
    CHECK(browse_child("C:\\Games", "disc.iso", false) == "C:\\Games\\disc.iso");
    CHECK(browse_child("C:\\", "Games", true) == "C:\\Games\\");
#else
    CHECK(browse_parent("/home/deck/Downloads/") == "/home/deck/");
    CHECK(browse_parent("/home") == "/");
    CHECK(browse_parent("/").empty());
    CHECK(browse_child("/run/media/deck/SD", "disc.iso", false) == "/run/media/deck/SD/disc.iso");
    CHECK(browse_child("/home/deck/", "Games", true) == "/home/deck/Games/");
#endif
}
