// The build information's text (base/build_info.h): the log's first lines, --version and the crash note's line. How it
// is resolved: tests/cmake/test_build_info.cmake. No game data.

#include "test_framework.h"

#include "base/app_identity.h"
#include "base/build_info.h"
#include "base/log_file.h"

#include <algorithm>
#include <string>

using namespace gt3r;

namespace {

const std::string kApp = "ea223642964ffaf8df40ea18befab9ba37153730", kEngine = "8a882f370000000000000000000000000000000a";

BuildInfo sample() {
    BuildInfo b;
    b.source = {"Copyright (c) 2026 Someone", "github.com/example/app", "github.com/Example/app", kApp, TreeState::Clean, ""};
    b.branch = "master";
    b.tag = "v1.2.3";
    b.configuration = "Release";
    b.platform = "Linux x86_64";
    b.compiler = "Clang 21.1.0";
    b.built = "2026-12-19 23:42:00 UTC";
    return b;
}

} // namespace

TEST(build_info_one_tree) {
    CHECK(format_build_info(sample(), "An App", "1.2.3") == "An App 1.2.3\n"
                                                            "Copyright (c) 2026 Someone\n"
                                                            "\n"
                                                            "Source:          github.com/Example/app\n"
                                                            "Revision:        " + kApp + "\n"
                                                            "Branch:          master\n"
                                                            "Tag:             v1.2.3\n"
                                                            "Build:           Release, Linux x86_64\n"
                                                            "Compiler:        Clang 21.1.0\n"
                                                            "Built:           2026-12-19 23:42:00 UTC\n");
}

TEST(build_info_engine_tree) {
    BuildInfo b = sample();
    b.source.state = TreeState::Modified;
    b.source.changes = "0123456789abcdef";
    b.has_engine = true;
    b.engine = {"Copyright (c) 2026 Someone", "github.com/example/engine", "github.com/example/engine", kEngine, TreeState::Modified, "fedcba9876543210"};
    b.engine_recorded = kApp;
    const std::string s = format_build_info(b, "An App", "1.2.3");
    CHECK(s.find("\nRevision:        " + kApp + "-dirty\nChanges:         sha256 0123456789abcdef\n") != std::string::npos);
    CHECK(s.find("\nEngine:          github.com/example/engine\nEngine revision: " + kEngine +
                 "-dirty\nEngine changes:  sha256 fedcba9876543210\nEngine recorded: " + kApp + "\nBuild:") != std::string::npos);
    b.engine_recorded = kEngine; // the recorded commit: not repeated
    CHECK(format_build_info(b, "An App", "1.2.3").find("recorded") == std::string::npos);
    CHECK(format_build_line(b, "An App", "1.2.3") ==
          "An App 1.2.3, revision " + kApp + "-dirty, engine revision " + kEngine + "-dirty, Release, Linux x86_64");
}

// A fork: its own copyright line beside the project's, and the project's repository under its own.
TEST(build_info_fork) {
    BuildInfo b = sample();
    b.also = "\nCopyright (c) 2027 Someone Else\nCopyright (c) 2028 A Third";
    b.source.repository = "github.com/else/app";
    b.source.state = TreeState::Modified;
    b.source.changes = "0123456789abcdef";
    b.has_engine = true;
    b.engine = {"Copyright (c) 2026 Someone", "github.com/example/engine", "", kEngine, TreeState::Modified, "fedcba9876543210"};
    b.engine_recorded = kApp;
    const std::string s = format_build_info(b, "Another App", "1.2.3");
    CHECK(s.rfind("Another App 1.2.3\nCopyright (c) 2026 Someone\nCopyright (c) 2027 Someone Else\nCopyright (c) 2028 A Third\n\n"
                  "Source:          github.com/else/app\nUpstream:        github.com/example/app\n", 0) == 0);
    CHECK(format_build_line(b, "Another App", "1.2.3").find(", from github.com/else/app (upstream github.com/example/app)") !=
          std::string::npos);
    CHECK(s.find("\nEngine:          Unknown\nEngine upstream: github.com/example/engine\n") != std::string::npos);
    CHECK(std::count(s.begin(), s.end(), '\n') + 1 <= 20); // (and the log's "Started": the longest there is)
}

TEST(build_info_unknown) {
    const std::string s = format_build_info(BuildInfo{}, "An App", "1.2.3");
    for (const char* label : {"Source:          ", "Revision:        ", "Branch:          ", "Tag:             ", "Compiler:        ",
                              "Built:           "})
        CHECK(s.find(std::string(label) + "Unknown\n") != std::string::npos);
    SourceInfo given{"", "", "", kApp, TreeState::Unknown, ""}; // a commit nobody checked the files against
    CHECK(given.revision_text() == kApp + " (unverified)");
}

TEST(build_info_heads_the_log) {
    const std::string s = log_file::session_header();
    CHECK(s.rfind(app_identity().name + " " + app_identity().version +
                  "\nCopyright (c) 2026 Matthew Pulsipher and the GT3 Revisited contributors\n", 0) == 0);
    CHECK(s.find("\nStarted:         ") != std::string::npos);
    CHECK(std::count(s.begin(), s.end(), '\n') <= 20);
    const BuildInfo& b = build_info();
    CHECK(!b.platform.empty() && !b.compiler.empty() && b.built.size() == 23);
    CHECK(b.attribution.project == "GT3R" && b.attribution.verifies(b.source));
    CHECK(!b.has_engine); // (the engine's own game)
    CHECK(&b == &build_info());
    const std::string embedded = b.embedded;
    CHECK(embedded.rfind("build-info|app-notice=" + b.source.copyright + "|app-upstream=" + b.source.upstream + "|engine-notice=" +
                             b.source.copyright + "|engine-upstream=" + b.source.upstream + "|app-attribution=1:GT3R:preserve-authorship:" +
                             b.attribution.digest + "|app=" + b.source.repository + "|app-revision=" + b.source.revision + "|", 0) == 0);
}

TEST(build_info_credit) {
    SourceInfo s = sample().source;
    CHECK(s.made_by() == "Someone");
    s.copyright = "Copyright (c) 2026-2027 Someone and the 3 others";
    CHECK(s.made_by() == "Someone and the 3 others");
    s.copyright = "Someone";
    CHECK(s.made_by() == "Someone");
    CHECK(!s.fork()); // (letter case aside, the project's own repository)
    s.repository = "github.com/other/app";
    CHECK(s.fork());
    s.repository = ""; // nothing says where the tree came from
    CHECK(s.elsewhere() && !s.fork());
    CHECK(build_info().source.made_by().find("GT3 Revisited contributors") != std::string::npos);
}
