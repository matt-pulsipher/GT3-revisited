#pragma once

// A race's course file and scene (all but its GPU uploads), worked out on a thread while the menus' transition to the
// race runs (GameFlow::pending_request), so the race's load (RaceScreen::start) finds them made and only uploads the
// scene. One at a time: the race's load takes it; a result nobody takes is let go of (forget_course_ahead) when the
// disc is closed.

#include "base/bytes.h"
#include "race/race_scene.h"
#include "render/deferred_uploads.h"

#include <functional>
#include <memory>
#include <string>

namespace gt3r {
class Vfs;
}
namespace gt3r::render {
class GpuContext;
}

namespace gt3r::race {

struct CourseAhead {
    std::shared_ptr<const Bytes> file;          // null: it could not be read
    std::unique_ptr<CourseScene> scene;         // null: not built (the file alone)
    render::DeferredUploads uploads;            // the scene's, for the GPU's thread
};

// Starts `label`'s course (`path` on `vfs`, a CourseScene with `sheen`) on a thread, unless one is under way or made.
// The thread keeps `vfs` (and so its disc) open while it reads. No thread is made (the race's load builds as before) when
// `vfs` is null, `path` is empty or the system has no thread to give.
void build_course_ahead(std::shared_ptr<Vfs> vfs, render::GpuContext& gpu, const std::string& path, const std::string& label,
                        bool sheen);
// The one started for exactly these, once made (waiting for it); null when none was. One started for something else is
// let go here.
std::unique_ptr<CourseAhead> take_course_ahead(const Vfs* vfs, const std::string& path, const std::string& label, bool sheen);
// Waits for the one under way and lets go of it and of what it made: the disc is closing (or the app ends), and the
// GPU context goes with it.
void forget_course_ahead();

// build_course_ahead's bookkeeping with the work given (tests).
void start_course_ahead(const Vfs* vfs, const std::string& path, const std::string& label, bool sheen,
                        std::function<std::unique_ptr<CourseAhead>()> work);

} // namespace gt3r::race
