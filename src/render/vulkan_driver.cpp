#include "render/vulkan_driver.h"

#include "base/config.h"
#include "base/file.h"
#include "base/log.h"
#include "formats/json.h"
#include "vfs/mod_archive.h"

#include <SDL3/SDL.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>

#if GT3R_ADRENOTOOLS
#include <adrenotools/driver.h>
#include <android/api-level.h>
#include <dlfcn.h>
#include <sys/stat.h>
#include <unistd.h>
#define VK_NO_PROTOTYPES
#include <vulkan/vulkan.h>

// android/vulkan-shim/vulkan_shim.c
extern "C" void gt3r_vulkan_shim_set(PFN_vkGetInstanceProcAddr next);
#endif

namespace gt3r::render::vulkan_driver {

namespace {

constexpr size_t kMaxMeta = 64 * 1024;
constexpr int kFramesToTrust = 300; // (frame_presented)

struct State {
    bool prepared = false, active = false;
    int frames = 0;      // shown on it
    std::string mark;    // (the start's mark: frame_presented)
    std::string requested, in_use;
};

State& state() {
    static State s;
    return s;
}

bool ends_with_zip(const std::string& name) {
    return name.size() > 4 && to_lower(name.substr(name.size() - 4)) == ".zip";
}

std::string base_name(const std::string& path) {
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

// The package's meta.json entry: at the top of the zip, or in its only top folder.
const ZipArchive::Entry* meta_entry(const ZipArchive& zip) {
    const ZipArchive::Entry* found = nullptr;
    for (const ZipArchive::Entry& e : zip.entries()) {
        if (e.dir || e.symlink || base_name(e.name) != "meta.json") continue;
        if (!found || e.name.size() < found->name.size()) found = &e;
    }
    return found;
}

// The library `name` beside meta.json.
const ZipArchive::Entry* library_entry(const ZipArchive& zip, const ZipArchive::Entry& meta, const std::string& name) {
    const std::string folder = meta.name.substr(0, meta.name.size() - std::string("meta.json").size());
    for (const ZipArchive::Entry& e : zip.entries())
        if (!e.dir && !e.symlink && e.name == folder + name) return &e;
    return nullptr;
}

#if GT3R_ADRENOTOOLS

std::string api_version_text(uint32_t v) {
    char b[32];
    std::snprintf(b, sizeof b, "%u.%u.%u", VK_API_VERSION_MAJOR(v), VK_API_VERSION_MINOR(v), VK_API_VERSION_PATCH(v));
    return b;
}

// The folder of libmain.so and the hook libraries (the app's nativeLibraryDir, with a '/'), or "" when the native
// libraries are read from inside the APK (no useLegacyPackaging: libadrenotools cannot load its hooks from there).
std::string native_library_dir() {
    Dl_info info{};
    if (!dladdr(reinterpret_cast<void*>(&native_library_dir), &info) || !info.dli_fname) return {};
    const std::string path = info.dli_fname;
    if (path.find('!') != std::string::npos) return {};
    const size_t slash = path.find_last_of('/');
    return slash == std::string::npos ? std::string() : path.substr(0, slash + 1);
}

// Unpacks the package's library into `dir` (the app's cache: a library cannot be loaded from shared storage), unless
// the same package (by its zip's size and date) is there already. Read-only: Android 14 loads no writable code.
bool unpack(const Package& p, const std::string& dir, std::string* error) {
    const std::string lib = dir + p.library, stamp_path = dir + "package.txt";
    const std::optional<s64> mtime = host_file_mtime(p.zip);
    std::unique_ptr<ZipArchive> zip = ZipArchive::open(p.zip, error);
    if (!zip) return false;
    const ZipArchive::Entry* meta = meta_entry(*zip);
    const ZipArchive::Entry* entry = meta ? library_entry(*zip, *meta, p.library) : nullptr;
    if (!entry) {
        *error = "no " + p.library + " in it";
        return false;
    }
    char stamp[256];
    std::snprintf(stamp, sizeof stamp, "%s %llu %llu %lld %08x\n", p.library.c_str(), (unsigned long long)entry->size,
                  (unsigned long long)entry->compressed, (long long)mtime.value_or(0), unsigned(entry->crc));
    if (const std::optional<Bytes> had = read_host_file(stamp_path);
        had && std::string(had->begin(), had->end()) == stamp && host_path_exists(lib))
        return true;
    host_make_dir(dir);
    for (const HostDirEntry& e : host_dir_entries(dir))
        if (!e.dir) host_remove(dir + e.name);
    const std::string part = lib + ".part";
    std::FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) {
        *error = "cannot write " + part;
        return false;
    }
    const bool ok = zip->read(*entry, [f](const u8* data, size_t n) { return std::fwrite(data, 1, n, f) == n; }, error);
    if (std::fclose(f) != 0 || !ok) {
        if (error->empty()) *error = "cannot write " + part;
        host_remove(part);
        return false;
    }
    chmod(part.c_str(), 0444);
    if (!host_rename(part, lib)) {
        *error = "cannot rename " + part;
        host_remove(part);
        return false;
    }
    write_host_file(stamp_path, ByteSpan(reinterpret_cast<const u8*>(stamp), std::strlen(stamp)));
    return true;
}

// What the Vulkan loader opened through libadrenotools finds: an instance, its first GPU and the driver behind it
// (VkPhysicalDeviceDriverProperties), logged. False when there is no GPU through it.
bool probe(PFN_vkGetInstanceProcAddr gipa, const Package& p, std::string* error) {
    const auto create_instance = reinterpret_cast<PFN_vkCreateInstance>(gipa(nullptr, "vkCreateInstance"));
    const auto instance_version = reinterpret_cast<PFN_vkEnumerateInstanceVersion>(gipa(nullptr, "vkEnumerateInstanceVersion"));
    if (!create_instance) {
        *error = "no vkCreateInstance";
        return false;
    }
    uint32_t loader_version = VK_API_VERSION_1_0;
    if (instance_version) instance_version(&loader_version);
    VkApplicationInfo app{};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "gpu driver check";
    app.apiVersion = loader_version >= VK_API_VERSION_1_1 ? VK_API_VERSION_1_1 : VK_API_VERSION_1_0;
    VkInstanceCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    info.pApplicationInfo = &app;
    VkInstance instance = VK_NULL_HANDLE;
    if (const VkResult r = create_instance(&info, nullptr, &instance); r != VK_SUCCESS) {
        *error = "vkCreateInstance failed (" + std::to_string(int(r)) + ")";
        return false;
    }
    const auto destroy = reinterpret_cast<PFN_vkDestroyInstance>(gipa(instance, "vkDestroyInstance"));
    const auto enumerate = reinterpret_cast<PFN_vkEnumeratePhysicalDevices>(gipa(instance, "vkEnumeratePhysicalDevices"));
    const auto properties = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties>(gipa(instance, "vkGetPhysicalDeviceProperties"));
    const auto properties2 = reinterpret_cast<PFN_vkGetPhysicalDeviceProperties2>(gipa(instance, "vkGetPhysicalDeviceProperties2"));
    bool ok = false;
    uint32_t count = 0;
    VkPhysicalDevice gpu = VK_NULL_HANDLE;
    if (enumerate && properties) {
        count = 1;
        const VkResult r = enumerate(instance, &count, &gpu);
        if ((r != VK_SUCCESS && r != VK_INCOMPLETE) || count == 0) gpu = VK_NULL_HANDLE;
    }
    if (!gpu) {
        *error = "no GPU through it (vkEnumeratePhysicalDevices)";
    } else {
        VkPhysicalDeviceProperties props{};
        properties(gpu, &props);
        VkPhysicalDeviceDriverProperties driver{};
        driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
        bool have_driver = false;
        if (properties2 && props.apiVersion >= VK_API_VERSION_1_2) {
            VkPhysicalDeviceProperties2 p2{};
            p2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            p2.pNext = &driver;
            properties2(gpu, &p2);
            have_driver = true;
        }
        LOG_INFO("GPU driver: %s on %s: Vulkan %s, driver %s%s%s (id %d), version 0x%08x", p.id.c_str(), props.deviceName,
                 api_version_text(props.apiVersion).c_str(), have_driver ? driver.driverName : "?",
                 have_driver && *driver.driverInfo ? ", " : "", have_driver ? driver.driverInfo : "",
                 have_driver ? int(driver.driverID) : -1, props.driverVersion);
        ok = true;
        // A package that is not the GPU maker's own (Mesa's Turnip, malisx2) and comes up as the maker's driver:
        // libadrenotools' hook fell back to the system's.
        const char* maker = !have_driver ? nullptr
                          : driver.driverID == VK_DRIVER_ID_QUALCOMM_PROPRIETARY ? "qualcomm"
                          : driver.driverID == VK_DRIVER_ID_ARM_PROPRIETARY ? "arm"
                          : driver.driverID == VK_DRIVER_ID_IMAGINATION_PROPRIETARY ? "imagination"
                          : driver.driverID == VK_DRIVER_ID_SAMSUNG_PROPRIETARY ? "samsung"
                                                                                  : nullptr;
        if (maker && to_lower(p.vendor) != maker && to_lower(p.vendor).find(std::string(maker) + " ") != 0) {
            *error = std::string("the GPU still reports its maker's own driver (") + driver.driverName +
                     "): the package's library was not loaded";
            ok = false;
        }
    }
    if (destroy) destroy(instance, nullptr);
    return ok;
}

// A line from the driver's stand-in (android/vulkan-shim/driver_wrap.c), for the log.
void driver_note(const char* line) { LOG_INFO("GPU driver: %s", line); }

// Opens the package through libadrenotools: its vkGetInstanceProcAddr, or null with *error.
PFN_vkGetInstanceProcAddr open_package(const Package& p, std::string* error) {
    const int api = android_get_device_api_level();
    if (api < p.min_api) {
        *error = "it needs Android API level " + std::to_string(p.min_api) + ", this device has " + std::to_string(api);
        return nullptr;
    }
    const std::string hooks = native_library_dir();
    if (hooks.empty() || !host_path_exists(hooks + "libmain_hook.so") || !host_path_exists(hooks + "libhook_impl.so")) {
        *error = "the app's native libraries are not extracted (" + (hooks.empty() ? std::string("in the APK") : hooks) +
                 "): build it with useLegacyPackaging";
        return nullptr;
    }
    const char* cache = SDL_GetAndroidCachePath();
    if (!cache) {
        *error = std::string("no cache folder: ") + SDL_GetError();
        return nullptr;
    }
    const std::string dir = std::string(cache) + "/gpu_drivers/" + p.id + "/";
    host_make_dir(std::string(cache) + "/gpu_drivers");
    if (!unpack(p, dir, error)) {
        *error = "cannot unpack " + p.zip + ": " + *error;
        return nullptr;
    }
    // The stand-in (android/vulkan-shim/driver_wrap.c) loaded in the driver's place, beside it: the system's loader gets
    // the driver's functions under the names it asks for, and the names the driver lacks are logged.
    // GT3R_DRIVER_WRAP=0: the driver as it is.
    const std::string wrap = "libgt3r_driver_wrap.so";
    const char* wrap_env = SDL_getenv("GT3R_DRIVER_WRAP");
    bool wrapped = !(wrap_env && *wrap_env == '0');
    if (wrapped) {
        host_remove(dir + wrap);
        if (host_copy_file(hooks + wrap, dir + wrap)) {
            chmod((dir + wrap).c_str(), 0444);
            char note[32];
            std::snprintf(note, sizeof note, "%llx", (unsigned long long)reinterpret_cast<uintptr_t>(&driver_note));
            setenv("GT3R_VULKAN_DRIVER_NOTE", note, 1);
            setenv("GT3R_VULKAN_DRIVER_REAL", p.library.c_str(), 1);
        } else {
            LOG_WARN("GPU driver: cannot copy %s beside the driver; the driver as it is", wrap.c_str());
            wrapped = false;
        }
    }
    void* loader = adrenotools_open_libvulkan(RTLD_NOW | RTLD_LOCAL, ADRENOTOOLS_DRIVER_CUSTOM, nullptr, hooks.c_str(),
                                              dir.c_str(), (wrapped ? wrap : p.library).c_str(), nullptr, nullptr);
    if (!loader) {
        *error = "libadrenotools could not open Vulkan with it";
        return nullptr;
    }
    // (never closed: SDL may open Vulkan again for another device; the loader and the driver stay for the process)
    auto gipa = reinterpret_cast<PFN_vkGetInstanceProcAddr>(dlsym(loader, "vkGetInstanceProcAddr"));
    if (!gipa) {
        *error = "no vkGetInstanceProcAddr in the loader libadrenotools opened";
        return nullptr;
    }
    if (!probe(gipa, p, error)) return nullptr;
    return gipa;
}

#endif // GT3R_ADRENOTOOLS

} // namespace

bool supported() {
#if GT3R_ADRENOTOOLS
    return true;
#else
    return false;
#endif
}

bool is_system(const std::string& choice) {
    const std::string c = to_lower(trim(choice));
    return c.empty() || c == "system" || c == "default";
}

std::vector<Package> find_packages(const std::string& folder) {
    std::vector<Package> out;
    if (folder.empty()) return out;
    const std::string dir = folder.back() == '/' || folder.back() == '\\' ? folder : folder + "/";
    for (const HostDirEntry& e : host_dir_entries(dir)) {
        if (e.dir || !ends_with_zip(e.name)) continue;
        Package p;
        p.id = e.name.substr(0, e.name.size() - 4);
        p.zip = dir + e.name;
        std::string error;
        std::unique_ptr<ZipArchive> zip = ZipArchive::open(p.zip, &error);
        const ZipArchive::Entry* meta = zip ? meta_entry(*zip) : nullptr;
        std::optional<Bytes> text;
        if (meta) text = zip->read_all(*meta, kMaxMeta, &error);
        if (!text) {
            LOG_WARN("GPU driver package %s: %s", p.zip.c_str(), !zip ? error.c_str() : !meta ? "no meta.json" : error.c_str());
            continue;
        }
        try {
            const json::Value m = json::Value::parse(std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
            p.name = m["name"].string(), p.description = m["description"].string(), p.author = m["author"].string();
            p.vendor = m["vendor"].string(), p.package_version = m["packageVersion"].string();
            p.driver_version = m["driverVersion"].string(), p.library = m["libraryName"].string();
            p.min_api = m["minApi"].integer(0);
        } catch (const std::exception& x) {
            LOG_WARN("GPU driver package %s: meta.json: %s", p.zip.c_str(), x.what());
            continue;
        }
        // (a plain file name: it is unpacked under that name)
        if (p.library.empty() || p.library.find_first_of("/\\") != std::string::npos || p.library[0] == '.') {
            LOG_WARN("GPU driver package %s: meta.json names no usable libraryName", p.zip.c_str());
            continue;
        }
        if (!library_entry(*zip, *meta, p.library)) {
            LOG_WARN("GPU driver package %s: no %s beside its meta.json", p.zip.c_str(), p.library.c_str());
            continue;
        }
        if (p.name.empty()) p.name = p.id;
        out.push_back(std::move(p));
    }
    std::sort(out.begin(), out.end(), [](const Package& a, const Package& b) { return to_lower(a.id) < to_lower(b.id); });
    return out;
}

const Package* find_package(const std::vector<Package>& packages, const std::string& choice) {
    const std::string c = to_lower(trim(choice));
    for (const Package& p : packages)
        if (to_lower(p.id) == c) return &p;
    for (const Package& p : packages)
        if (to_lower(p.name) == c) return &p;
    return nullptr;
}

bool prepare(const std::string& choice, const std::string& folder) {
    State& s = state();
    if (s.prepared) return s.active;
    s.prepared = true;
    s.requested = is_system(choice) ? std::string() : std::string(trim(choice));
    if (s.requested.empty()) return false;
    const std::vector<Package> packages = find_packages(folder);
    const Package* p = find_package(packages, s.requested);
    if (!p) {
        std::string names;
        for (const Package& q : packages) names += (names.empty() ? "" : ", ") + q.id;
        LOG_WARN("GPU driver: no package \"%s\" in %s (%s); the system's driver instead", s.requested.c_str(), folder.c_str(),
                 names.empty() ? "none there" : ("there: " + names).c_str());
        return false;
    }
    LOG_INFO("GPU driver: %s (%s%s%s, %s, %s by %s; %s)", p->id.c_str(), p->name.c_str(), p->package_version.empty() ? "" : " ",
             p->package_version.c_str(), p->driver_version.c_str(), p->vendor.c_str(), p->author.c_str(), p->description.c_str());
#if GT3R_ADRENOTOOLS
    // The last start on this package left its mark: it crashed or hung on the way (frame_presented).
    if (const char* cache = SDL_GetAndroidCachePath()) {
        host_make_dir(std::string(cache) + "/gpu_drivers");
        s.mark = std::string(cache) + "/gpu_drivers/starting.txt";
        if (const std::optional<Bytes> had = read_host_file(s.mark); had && std::string(had->begin(), had->end()) == p->id) {
            host_remove(s.mark);
            s.mark.clear();
            LOG_WARN("GPU driver: the last start on %s stopped before showing %d frames; the system's driver this time "
                     "(%s again at the next start; [video] gpu_driver = system to stop)", p->id.c_str(), kFramesToTrust, p->id.c_str());
            return false;
        }
        write_host_file(s.mark, ByteSpan(reinterpret_cast<const u8*>(p->id.data()), p->id.size()));
    }
    std::string error;
    const PFN_vkGetInstanceProcAddr gipa = open_package(*p, &error);
    if (!gipa) {
        LOG_WARN("GPU driver: %s not loaded: %s; the system's driver instead", p->id.c_str(), error.c_str());
        if (!s.mark.empty()) host_remove(s.mark), s.mark.clear();
        return false;
    }
    gt3r_vulkan_shim_set(gipa);
    SDL_SetHint(SDL_HINT_VULKAN_LIBRARY, "libgt3r_vulkan_shim.so");
    s.active = true;
    s.in_use = p->id;
    return true;
#else
    LOG_WARN("GPU driver: custom drivers need the Android arm64 build; the system's driver instead");
    return false;
#endif
}

bool active() { return state().active; }

void use_system() {
    State& s = state();
    if (!s.active) return;
    LOG_WARN("GPU driver: no Vulkan device on %s (%s); the system's driver instead", s.in_use.c_str(), SDL_GetError());
    SDL_ResetHint(SDL_HINT_VULKAN_LIBRARY);
    if (!s.mark.empty()) host_remove(s.mark), s.mark.clear();
    s.active = false;
    s.in_use.clear();
}

void frame_presented() {
    State& s = state();
    if (!s.active || s.mark.empty() || ++s.frames < kFramesToTrust) return;
    host_remove(s.mark);
    s.mark.clear();
    LOG_INFO("GPU driver: %s has shown %d frames", s.in_use.c_str(), kFramesToTrust);
}

const std::string& requested() { return state().requested; }
const std::string& in_use() { return state().in_use; }

} // namespace gt3r::render::vulkan_driver
