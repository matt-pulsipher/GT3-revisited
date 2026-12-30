#pragma once

// Required online courses. Only the selected course's recipe and its own inputs travel.
// Disc references stay labels. The game builds the recipe in memory and checks the road
// against the host's before installation. No path from the wire is used as an install path.

#include "base/config.h"
#include "game/mod_package.h"
#include "net/session.h"

#include <functional>

namespace gt3r::game {

using CourseFileReader = std::function<std::optional<Bytes>(const std::string&)>;

struct CourseInput {
    Bytes course, drivers; // the native course and, where separate, its computer drivers
};

// A game may also share menu fields in [course], [menu] and [pictures].
// Only explicitly recognized picture keys can supply an input file.
enum class CourseMenuField { Unknown, Text, Description, Picture };

// The two games read different course formats. prepare converts a local glTF source to native data
// before sending. check builds from the supplied files (empty reader: the actual mounted course),
// validates the result as for a race, and returns the digest of the road. Both throw FormatError.
struct CourseFormat {
    const char* folder; // the mod's own file under files/ (empty: GT3's regional folders)
    bool separate_drivers;
    void (*prepare)(CourseInput&, const std::string& part, const Vfs&, const std::string& label);
    std::string (*check)(const Vfs&, const std::string& label, const IniDocument&, const CourseFileReader&);
    CourseMenuField (*menu_field)(std::string_view section, std::string_view key) = nullptr;
};

const CourseFormat& gt3_course_format();
bool valid_course_label(std::string_view label);

// Build and check an active mod course, or check the received package entirely in memory.
// Throws FormatError on an unsafe or incomplete package or a course that cannot be raced here.
struct CoursePackage {
    net::CourseMod offer;
    Bytes blob;
};
CoursePackage build_course_package(const Vfs& vfs, const CourseFormat& format, const std::string& label);
ModPackage read_course_package(ByteSpan blob, const Vfs& vfs, const CourseFormat& format, const std::string& label,
                               const std::string& expected_name = {});

// One session's selected course, shared by the lobby pages and scripted races. The game supplies
// its database lookup and the rescan which refreshes that database and the lobby after a download.
struct CourseLibrary {
    const Vfs& vfs;
    const CourseFormat& format;
    std::string mods_dir;
    enum class Kind { Missing, Disc, Mod };
    std::function<Kind(const std::string&)> kind;
    std::function<void()> rescan;
    // Only a new installation, after the rescan and final offer check.
    std::function<void(const std::string& hash)> installed{};
};

// Host: fill in Settings before publishing. Unchanged selections reuse the session's offer.
// Returns a reason if the host must choose another course.
std::string offer_course(net::Session& session, net::Settings& settings, const CourseLibrary& library);

class CourseDownload {
public:
    // Guest: check the current selection and any completed transfer. A failure is terminal for
    // this lobby. The caller shows the reason and returns to the connection page.
    std::string update(net::Session& session, const CourseLibrary& library, bool external_source = false);
    const std::string& prompt() const { return prompt_; }
    bool prompting() const { return !prompt_.empty(); }
    void accept(net::Session& session);

private:
    std::string prompt_, accepted_; // consent is specific to the displayed package
};

} // namespace gt3r::game
