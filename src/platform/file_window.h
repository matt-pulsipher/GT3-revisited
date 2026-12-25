#pragma once
// The file and folder windows on the desktop: SDL's (the desktop's own file window), or the game's own browser, a page of the
// game that the app registers. The game's browser takes over where the desktop's window cannot be used: in a VR headset, which
// shows only the game's pages, and on a desktop whose file window cannot open (SDL answers with an error: no desktop portal and
// no zenity), where it opens in the failed window's place. Desktops only: on Android (phones and the Meta Quest) and iOS
// show_file_window is SDL's window alone, as it always was, whatever the settings below.

#include <SDL3/SDL_dialog.h>

#include <functional>
#include <string>
#include <vector>

namespace gt3r::platform {

#if defined(SDL_PLATFORM_ANDROID)
// Files can outlive the process that launched it. Take the activity's answer once
// at startup, then only while waiting for a selection on the game thread.
class AndroidDiscPicker {
public:
    void start(std::string& error);
    bool pending() const { return pending_; }
    void take(std::string& path, std::string& error);

private:
    bool pending_ = false;
};
#endif

struct FileWindowRequest {
    enum class Kind { OpenFile, OpenFolder, SaveFile } kind = Kind::OpenFile;
    std::vector<std::string> extensions; // a file's, lower case without the dot; empty: any file
    std::string name;                    // SaveFile: the file's name to start with
    std::string start;                   // the folder SDL's window starts in; empty: the platform's choice
    std::string browse_start;            // the game's browser's (a file's path: its folder); empty: `start`, else Downloads
    std::string title;                   // the game's browser's heading ("Choose a disc image"); empty: one for the kind
};

// The answer, once: the chosen path ("" when the player cancelled), or why no window could be shown. From any thread (SDL's
// dialog thread); the game's browser answers on the main thread.
using FileWindowAnswer = std::function<void(std::string path, std::string error)>;
using GameFileBrowser = std::function<void(FileWindowRequest request, FileWindowAnswer answer)>;

// The app's browser (called on the main thread), and whether it comes first (a headset; a scripted run's GT3R_DIALOG=browser).
void set_game_file_browser(GameFileBrowser browser);
void set_game_file_browser_first(bool first);
bool game_file_browser_first();

// The extensions of SDL's filters ("iso;chd" -> iso, chd; "*" adds none): the game's browser lists those files, or every
// file when there are none.
std::vector<std::string> filter_extensions(const SDL_DialogFileFilter* filters, int count);

// Shows the file window: the game's browser when it comes first, else SDL's, and the game's browser after all when SDL's
// cannot open. `filters` must live until the window answers (SDL's rule).
void show_file_window(SDL_Window* window, const FileWindowRequest& request, const SDL_DialogFileFilter* filters, int count,
                      FileWindowAnswer answer);

// The game's browser's folders, the same in every game. Folders end in the platform's separator ('\\' on Windows, '/'
// elsewhere); both separators are read.
struct BrowsePlace {
    std::string name, dir;
};
// Home, Downloads and Documents (SDL's user folders), then the drives: Windows' drive letters, macOS's /Volumes, the memory
// cards and USB drives Linux mounted (/run/media, /media).
std::vector<BrowsePlace> browse_places();
// The folder to start in: `start` (a file's path: its folder) when it is there, else Downloads, else the home folder.
std::string browse_start_folder(const std::string& start);
// The folder above `dir`; empty at a root ("/", "C:\\").
std::string browse_parent(const std::string& dir);
// A file or folder (a folder: with the separator) in `dir`.
std::string browse_child(const std::string& dir, const std::string& name, bool folder);
// Whether a file's name has one of `extensions` (any, when there are none).
bool browse_matches(const std::string& name, const std::vector<std::string>& extensions);
// A file's size for the browser's rows ("4.3 GB", "120 MB", "12 KB").
std::string browse_size_text(unsigned long long bytes);

} // namespace gt3r::platform
