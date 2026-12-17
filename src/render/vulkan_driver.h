#pragma once

// Custom Vulkan drivers on Android ([video] gpu_driver; docs/dev/PLATFORMS.md "Custom GPU drivers"). A driver package
// in the AdrenoTools format, as the Switch and Windows emulators take them (Eden, Yuzu, Winlator): a .zip with a
// meta.json (name, version, the library's file name, the lowest Android API level) and that library, e.g. Mesa's
// Turnip for Qualcomm's Adreno GPUs, or malisx2 for Arm's Mali GPUs. The packages sit in a folder of the user data (GpuOptions::gpu_driver_dir); the one
// chosen is unpacked into the app's private cache (where libraries may be loaded from), then libadrenotools
// (cmake/AdrenoTools.cmake) opens the system's Vulkan loader in a linker namespace of its own whose driver is that
// library. SDL then gets Vulkan from that loader through a small library (android/vulkan-shim) named in
// SDL_HINT_VULKAN_LIBRARY.
//
// Whatever goes wrong (no such package, an Android too old for it, no GPU through it, no SDL_GPU device on it) leaves
// the system's driver in use, with the reason in the log. Builds other than Android arm64 (GT3R_ADRENOTOOLS) only
// list the packages.

#include <string>
#include <vector>

namespace gt3r::render::vulkan_driver {

// A package found in the folder.
struct Package {
    std::string id;  // the zip's file name without ".zip": what [video] gpu_driver names
    std::string zip; // its path
    // meta.json's fields: "name", "description", "author", "vendor", "packageVersion", "driverVersion" (e.g.
    // "Vulkan 1.4.370"), "libraryName" (the library in the zip), "minApi" (the lowest Android API level)
    std::string name, description, author, vendor, package_version, driver_version, library;
    int min_api = 0;
};

// This build can load one (Android, arm64).
bool supported();

// The packages in `folder` (zips with a usable meta.json; the others are named in the log), by id.
std::vector<Package> find_packages(const std::string& folder);
// The package `choice` names: its id, or its meta.json name (either without regard to case). Null when none does.
const Package* find_package(const std::vector<Package>& packages, const std::string& choice);
// `choice` names the system's driver: empty, "system" or "default".
bool is_system(const std::string& choice);

// Before the SDL_GPU device is created: has SDL open the driver `choice` names from `folder` (the system's: nothing).
// True when SDL will use it; false with the reason logged otherwise. Once per process: later calls (another device)
// answer as the first did.
bool prepare(const std::string& choice, const std::string& folder);
// The custom driver is what SDL opens.
bool active();
// After no device could be made on it: the system's driver from now on (SDL_HINT_VULKAN_LIBRARY reset).
void use_system();
// Each frame shown (GpuContext::frame_presented). A start on a custom driver leaves a mark in the cache that a few
// hundred frames shown take away: a start that finds the mark of the same package (the last one crashed or hung before
// that, in the driver as like as not) uses the system's driver that once, says so in the log, and tries the package
// again at the next start.
void frame_presented();
// The choice the first prepare() was given (what the game started with), and the package in use ("" for the system's driver).
const std::string& requested();
const std::string& in_use();

} // namespace gt3r::render::vulkan_driver
