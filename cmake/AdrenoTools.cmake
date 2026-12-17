# Custom Vulkan drivers on Android (src/render/vulkan_driver.h, docs/dev/PLATFORMS.md "Custom GPU drivers"): an
# AdrenoTools package (a zip with meta.json and libvulkan_*.so, e.g. Mesa's Turnip for Adreno GPUs) loaded through
# libadrenotools (BSD-2-Clause, github.com/bylaws/libadrenotools) in its own linker namespace, as the Switch and
# Windows emulators do. arm64 only (libadrenotools builds for nothing else).
#
# Included by this project's CMakeLists.txt and by games built on the engine (GT4 Revisited's), after gt3r_engine:
# gt3r_add_vulkan_driver_support(<engine target>) links the engine (and so libmain.so) with libadrenotools and the shim
# SDL opens (android/vulkan-shim), and builds the hook libraries libadrenotools loads from the app's native library
# folder (which needs extracted native libraries: build.gradle's useLegacyPackaging).
function(gt3r_add_vulkan_driver_support engine_target)
  if(NOT ANDROID OR NOT CMAKE_ANDROID_ARCH_ABI STREQUAL "arm64-v8a")
    return()
  endif()
  include(FetchContent)
  # (the commit pins its submodule, liblinkernsbypass, which FetchContent checks out with it)
  FetchContent_Declare(adrenotools
    GIT_REPOSITORY https://github.com/bylaws/libadrenotools.git
    GIT_TAG 8fae8ce254dfc1344527e05301e43f37dea2df80)
  FetchContent_MakeAvailable(adrenotools)
  # The shim beside libmain.so (its own library: android/vulkan-shim/vulkan_shim.c says why).
  add_library(gt3r_vulkan_shim SHARED ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../android/vulkan-shim/vulkan_shim.c)
  # The hooks are only loaded at run time (libadrenotools opens them by name from the native library folder):
  # built and packaged with the app.
  # The stand-in libadrenotools loads in the driver's place (android/vulkan-shim/driver_wrap.c says why), copied beside the
  # unpacked driver at run time.
  add_library(gt3r_driver_wrap SHARED ${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../android/vulkan-shim/driver_wrap.c)
  target_link_libraries(gt3r_driver_wrap PRIVATE log dl)
  add_dependencies(gt3r_vulkan_shim main_hook hook_impl gt3r_driver_wrap)
  target_link_libraries(${engine_target} PUBLIC adrenotools gt3r_vulkan_shim)
  target_compile_definitions(${engine_target} PUBLIC GT3R_ADRENOTOOLS=1)
endfunction()
