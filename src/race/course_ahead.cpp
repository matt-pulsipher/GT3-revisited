#include "race/course_ahead.h"

#include "base/log.h"
#include "render/gpu_context.h"
#include "vfs/vfs.h"

#include <future>
#include <mutex>
#include <system_error>

namespace gt3r::race {

namespace {

struct Ahead {
    std::mutex mutex;
    const Vfs* vfs = nullptr;
    std::string path, label;
    bool sheen = true;
    std::future<std::unique_ptr<CourseAhead>> work;
};

Ahead& ahead() {
    static Ahead a;
    return a;
}

} // namespace

void start_course_ahead(const Vfs* vfs, const std::string& path, const std::string& label, bool sheen,
                        std::function<std::unique_ptr<CourseAhead>()> work) {
    Ahead& a = ahead();
    std::lock_guard lock(a.mutex);
    if (a.work.valid()) return; // (that one, or another not taken yet: the race's load lets it go)
    try {
        a.work = std::async(std::launch::async, std::move(work));
    } catch (const std::system_error& e) { // no thread to give: the race's load builds the course itself
        LOG_WARN("Race: course %s not built ahead: %s", label.c_str(), e.what());
        return;
    }
    a.vfs = vfs, a.path = path, a.label = label, a.sheen = sheen;
}

void build_course_ahead(std::shared_ptr<Vfs> vfs, render::GpuContext& gpu, const std::string& path, const std::string& label,
                        bool sheen) {
    if (!vfs || path.empty()) return;
    const Vfs* key = vfs.get();
    // (`vfs` is kept by the thread: the disc may be closed meanwhile.)
    start_course_ahead(key, path, label, sheen, [vfs = std::move(vfs), gpu = &gpu, path, label, sheen] {
        auto made = std::make_unique<CourseAhead>();
        try {
            std::optional<Bytes> f = vfs->read(path);
            if (!f) return made;
            made->file = std::make_shared<const Bytes>(std::move(*f));
            render::DeferredUploads::Scope scope(made->uploads);
            made->scene = std::make_unique<CourseScene>(*gpu, *made->file, label, sheen);
        } catch (const std::exception& e) {
            made->scene.reset(); // (its models' uploads are skipped)
            made->uploads = {};
            LOG_WARN("Race: course %s not built ahead: %s", label.c_str(), e.what());
        }
        return made;
    });
}

std::unique_ptr<CourseAhead> take_course_ahead(const Vfs* vfs, const std::string& path, const std::string& label, bool sheen) {
    Ahead& a = ahead();
    std::unique_lock lock(a.mutex);
    if (!a.work.valid()) return nullptr;
    const bool same = a.vfs == vfs && a.path == path && a.label == label && a.sheen == sheen;
    std::future<std::unique_ptr<CourseAhead>> work = std::move(a.work);
    lock.unlock();
    std::unique_ptr<CourseAhead> made = work.get(); // (waits for it; one for something else is let go)
    return same ? std::move(made) : nullptr;
}

void forget_course_ahead() {
    std::future<std::unique_ptr<CourseAhead>> work;
    {
        std::lock_guard lock(ahead().mutex);
        work = std::move(ahead().work);
    }
    if (work.valid()) work.wait();
}

} // namespace gt3r::race
