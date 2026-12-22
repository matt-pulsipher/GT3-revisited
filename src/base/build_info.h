#pragma once

// Which source tree, commit and compiler this program was built from. The data is compiled in
// (cmake/BuildInfo.cmake resolves it on every build); nothing is looked up at run time. The log
// file starts with it (base/log_file.h), a crash note repeats its short form
// (platform/crash_handlers.h) and --version prints it.

#include <string>

namespace gt3r {

enum class TreeState { Unknown, Clean, Modified };

// One source tree. "" is unknown.
struct SourceInfo {
    std::string copyright;  // the project's line in LICENSE
    std::string upstream;   // the project's own repository, "github.com/owner/repository"
    std::string repository; // the one this tree came from: upstream, or a fork of it
    std::string revision;   // the commit, without "-dirty"
    TreeState state = TreeState::Unknown; // whether tracked files differ from the commit
    std::string changes;    // Modified: the start of the changes' SHA-256

    // This tree came from another repository than the project's own, or nothing says from which.
    bool elsewhere() const;
    // It is known to come from another repository: a fork's build (Settings names both).
    bool fork() const { return !repository.empty() && elsewhere(); }
    // Who made it, from the copyright line: "Matthew Pulsipher and the GT3 Revisited contributors".
    std::string made_by() const;
    // "<commit>", "<commit>-dirty", "<commit> (unverified)" when the state is unknown, "Unknown".
    std::string revision_text() const;
};

// Attribution for one SourceInfo. Distribution name, repository and revision may change independently.
struct Attribution {
    unsigned schema = 0;
    std::string project;
    bool preserve_authorship = false;
    std::string digest;

    // Checks consistency with the original notice and upstream. For authenticity, also compare
    // digest against a value from a trusted build of this project.
    bool verifies(const SourceInfo& source) const;
};

struct BuildInfo {
    std::string also; // other copyright lines in LICENSE, each after a '\n'
    SourceInfo source;
    std::string branch;
    std::string tag; // "None" when the commit has no tag
    bool has_engine = false; // the engine is a source tree of its own (apps other than GT3 Revisited)
    SourceInfo engine;
    std::string engine_recorded; // the engine commit the app's commit records
    std::string configuration;   // "Release"
    std::string platform;        // "Linux x86_64"
    std::string compiler;        // "Clang 21.1.0"
    std::string built;           // "2026-12-19 23:42:00 UTC"
    // All of the above but the build's, as one string in the program file: `strings gt3r | grep build-info`.
    // Each build checks that its program has it (gt3r_check_build_info, cmake/BuildInfo.cmake).
    const char* embedded = "";
    Attribution attribution;
    Attribution engine_attribution; // when has_engine
};

const BuildInfo& build_info(); // generated

// The block at the top of the log, each line ending in '\n'. `name` and `version`: the app's
// (base/app_identity.h).
std::string format_build_info(const BuildInfo& info, const std::string& name, const std::string& version);
// The same for this program.
std::string build_info_text();
// One line: "GT3 Revisited 0.9.7, revision <commit>, Release, macOS arm64". A fork's names both repositories.
std::string format_build_line(const BuildInfo& info, const std::string& name, const std::string& version);

} // namespace gt3r
