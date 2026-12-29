#pragma once

// iOS: files (and the music folder) the player keeps outside the app (iCloud Drive, On My iPhone,
// other file providers) are read where they are, never copied (a disc image is 3.9 GB). The
// system's document picker hands the app a security-scoped URL: readable only after
// startAccessingSecurityScopedResource, and only in this run (a folder's with everything in
// it). A bookmark of it (kept in the app's user defaults, keyed by the path) gives the access
// back in later runs. Files in the app's own folder (the user data folder, Documents) need
// neither.

#include "base/config.h"

#include <SDL3/SDL_dialog.h>

#include <functional>
#include <string>

struct SDL_Window;

namespace gt3r::platform {

// iOS: the system's document picker over `window`, opening one file in place. `filters` as for
// SDL_ShowOpenFileDialog ("*" = any file). `done` gets the file's path, already readable, or ""
// when cancelled, on the main thread. False (and `done` never called) without a UIKit window,
// and elsewhere: SDL has no file dialog on iOS.
bool show_document_picker(SDL_Window* window, const SDL_DialogFileFilter* filters, int count,
                          std::function<void(std::string path)> done);
// iOS: the same for one folder (the music folder, read where it is).
bool show_folder_picker(SDL_Window* window, std::function<void(std::string path)> done);

// iOS: makes the remembered disc images ([game] disc and the recent discs) readable before they are
// opened or listed: picked files get their access back from their bookmarks (also those in
// other apps' folders), files that moved since are followed, and files of this app's own folder
// from an earlier install are moved to this one's (rebase_app_container_path). True when a path
// in `cfg` changed (for the caller to save). No-op elsewhere.
bool restore_disc_access(IniDocument& cfg, const std::string& data_dir);
// iOS: the same for a folder kept in `cfg` ([music] folder, [saves] folder). No-op elsewhere.
bool restore_folder_access(IniDocument& cfg, const char* section, const char* key, const std::string& data_dir);

} // namespace gt3r::platform
