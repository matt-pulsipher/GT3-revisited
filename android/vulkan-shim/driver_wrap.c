// libgt3r_driver_wrap.so: a custom Vulkan driver's stand-in (src/render/vulkan_driver.h). libadrenotools loads it in
// the driver's place, in the driver's linker namespace; it loads the real driver (GT3R_VULKAN_DRIVER_REAL, a library
// beside it) and hands the system's Vulkan loader the real driver's HAL module, but with the driver's
// vkGetInstanceProcAddr and vkGetDeviceProcAddr wrapped:
//
// - a function the driver has only under another name (vkFooKHR / vkFooEXT / vkFoo: the same function, promoted to
//   core or not) is handed out under the name asked for: a loader that takes it from the driver under one name only
//   (and calls it without looking: Android 17's with Mesa's Turnip stopped on a null function in its surface queries)
//   gets it all the same;
// - the names the driver has under none are written to the game's log (GT3R_VULKAN_DRIVER_NOTE: a function of the
//   game's, which takes a line) and to logcat (GT3R-driver).
//
// The loader opens the driver as a HAL module ("HMI", hardware/hwvulkan.h): the structures below are those of
// hardware/hardware.h and hardware/hwvulkan.h (not in the NDK).

#include <android/log.h>
#include <dlfcn.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef void (*vk_void_function)(void);
typedef vk_void_function (*vk_get_proc_addr)(void* handle, const char* name);

struct hw_module_t;
struct hw_device_t;
struct hw_module_methods_t {
    int (*open)(const struct hw_module_t* module, const char* id, struct hw_device_t** device);
};
struct hw_module_t {
    uint32_t tag;
    uint16_t module_api_version;
    uint16_t hal_api_version;
    const char* id;
    const char* name;
    const char* author;
    struct hw_module_methods_t* methods;
    void* dso;
    uint64_t reserved[32 - 7];
};
struct hw_device_t {
    uint32_t tag;
    uint32_t version;
    struct hw_module_t* module;
    uint64_t reserved[12];
    int (*close)(struct hw_device_t* device);
};
typedef struct {
    struct hw_device_t common;
    vk_void_function EnumerateInstanceExtensionProperties;
    vk_void_function CreateInstance;
    vk_get_proc_addr GetInstanceProcAddr;
} hwvulkan_device_t;

static const struct hw_module_t* real_module;
static hwvulkan_device_t* real_device;
static hwvulkan_device_t wrapped_device;
static vk_get_proc_addr real_gipa, real_gdpa;
static void (*note_fn)(const char*);
static int notes;

static void note(const char* line) {
    __android_log_print(ANDROID_LOG_INFO, "GT3R-driver", "%s", line);
    if (note_fn) note_fn(line);
}

// The driver's function `name` under its other names (NULL when it has none).
static vk_void_function other_name(vk_get_proc_addr gpa, void* handle, const char* name, const char** found) {
    static const char* const suffixes[] = {"KHR", "EXT"};
    char alt[256];
    const size_t n = strlen(name);
    if (n + 4 > sizeof alt) return NULL;
    for (size_t i = 0; i < 2; ++i) { // vkFooKHR -> vkFoo
        const size_t s = strlen(suffixes[i]);
        if (n > s && strcmp(name + n - s, suffixes[i]) == 0) {
            memcpy(alt, name, n - s);
            alt[n - s] = 0;
            vk_void_function f = gpa(handle, alt);
            if (f) return *found = suffixes[i], f;
        }
    }
    for (size_t i = 0; i < 2; ++i) { // vkFoo -> vkFooKHR, vkFooEXT
        snprintf(alt, sizeof alt, "%s%s", name, suffixes[i]);
        vk_void_function f = gpa(handle, alt);
        if (f) return *found = suffixes[i], f;
    }
    return NULL;
}

static vk_void_function resolve(vk_get_proc_addr gpa, void* handle, const char* name, const char* level) {
    vk_void_function f = gpa(handle, name);
    if (f || !name) return f;
    const char* how = NULL;
    f = other_name(gpa, handle, name, &how);
    char line[320];
    if (f) {
        snprintf(line, sizeof line, "%s %s: the driver's under another name (%s added or taken off)", level, name, how);
        note(line);
    } else if (notes < 200) {
        ++notes;
        snprintf(line, sizeof line, "%s %s: not in the driver", level, name);
        note(line);
    }
    return f;
}

static vk_void_function wrapped_gdpa(void* device, const char* name) {
    return real_gdpa ? resolve(real_gdpa, device, name, "device") : NULL;
}

static vk_void_function wrapped_gipa(void* instance, const char* name) {
    if (name && strcmp(name, "vkGetDeviceProcAddr") == 0) {
        vk_void_function f = real_gipa(instance, name);
        if (f) real_gdpa = (vk_get_proc_addr)f;
        return f ? (vk_void_function)wrapped_gdpa : NULL;
    }
    if (name && strcmp(name, "vkGetInstanceProcAddr") == 0) return (vk_void_function)wrapped_gipa;
    return resolve(real_gipa, instance, name, instance ? "instance" : "global");
}

static int wrapped_close(struct hw_device_t* device) {
    (void)device;
    return real_device && real_device->common.close ? real_device->common.close(&real_device->common) : 0;
}

static int wrapped_open(const struct hw_module_t* module, const char* id, struct hw_device_t** device) {
    (void)module;
    if (!real_module || !real_module->methods || !real_module->methods->open) return -ENOENT;
    struct hw_device_t* d = NULL;
    const int r = real_module->methods->open(real_module, id, &d);
    if (r != 0 || !d) return r != 0 ? r : -ENODEV;
    real_device = (hwvulkan_device_t*)d;
    real_gipa = real_device->GetInstanceProcAddr;
    wrapped_device = *real_device;
    wrapped_device.common.close = wrapped_close;
    wrapped_device.GetInstanceProcAddr = wrapped_gipa;
    *device = &wrapped_device.common;
    note("the driver opened through the wrapper");
    return 0;
}

static struct hw_module_methods_t wrapped_methods = {wrapped_open};

// The module the loader finds (dlsym "HMI"): the real driver's, with its open wrapped.
__attribute__((visibility("default"))) struct hw_module_t HMI;

__attribute__((constructor)) static void load_real_driver(void) {
    const char* hook = getenv("GT3R_VULKAN_DRIVER_NOTE");
    if (hook && *hook) note_fn = (void (*)(const char*))(uintptr_t)strtoull(hook, NULL, 16);
    const char* real = getenv("GT3R_VULKAN_DRIVER_REAL");
    char line[512];
    void* so = real && *real ? dlopen(real, RTLD_NOW | RTLD_LOCAL) : NULL;
    const struct hw_module_t* m = so ? (const struct hw_module_t*)dlsym(so, "HMI") : NULL;
    if (!m) {
        snprintf(line, sizeof line, "cannot load the driver %s: %s", real ? real : "(none named)", dlerror());
        note(line);
        return;
    }
    real_module = m;
    HMI = *m;
    HMI.methods = &wrapped_methods;
    snprintf(line, sizeof line, "the driver %s loaded (%s by %s)", real, m->name ? m->name : "?", m->author ? m->author : "?");
    note(line);
}
