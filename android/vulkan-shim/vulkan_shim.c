// libgt3r_vulkan_shim.so: the "Vulkan loader" SDL opens (SDL_HINT_VULKAN_LIBRARY) when the game runs on a custom GPU
// driver (src/render/vulkan_driver.h). SDL finds Vulkan through one function, vkGetInstanceProcAddr, which it looks up
// in the library it opened; this one hands out the vkGetInstanceProcAddr of the Vulkan loader libadrenotools opened in
// its own linker namespace (with the custom driver behind it), which SDL could not open by a path itself.
//
// Kept apart from libmain.so on purpose: SDL looks the function up in the library it opened and in what that library
// needs, so the game's own library could hand out the system's vkGetInstanceProcAddr instead. This one needs nothing
// but libc.

#include <stddef.h>

typedef void (*gt3r_vk_void_function)(void);
typedef gt3r_vk_void_function (*gt3r_vk_get_instance_proc_addr)(void* instance, const char* name);

static gt3r_vk_get_instance_proc_addr next_get_instance_proc_addr;

// The vkGetInstanceProcAddr to hand out (render/vulkan_driver.cpp), set before SDL opens this library.
__attribute__((visibility("default"))) void gt3r_vulkan_shim_set(gt3r_vk_get_instance_proc_addr next) {
    __atomic_store_n(&next_get_instance_proc_addr, next, __ATOMIC_RELEASE);
}

__attribute__((visibility("default"))) gt3r_vk_void_function vkGetInstanceProcAddr(void* instance, const char* name) {
    const gt3r_vk_get_instance_proc_addr next = __atomic_load_n(&next_get_instance_proc_addr, __ATOMIC_ACQUIRE);
    return next ? next(instance, name) : NULL;
}
