# Third-party dependencies. A system/package-manager install is preferred;
# otherwise the dependency is fetched and built from source so that Windows,
# Linux, macOS and Android builds all work without manual setup.

include(FetchContent)

# --- libchdr: read compressed DVD/CD disc images --------------------------
FetchContent_Declare(libchdr
  GIT_REPOSITORY https://github.com/rtissera/libchdr.git
  GIT_TAG v0.3.0
  GIT_SHALLOW TRUE
  EXCLUDE_FROM_ALL)
if(CMAKE_VERSION VERSION_LESS 3.28)
  # FetchContent's EXCLUDE_FROM_ALL option was added in 3.28.
  FetchContent_GetProperties(libchdr)
  if(NOT libchdr_POPULATED)
    FetchContent_Populate(libchdr)
    add_subdirectory(${libchdr_SOURCE_DIR} ${libchdr_BINARY_DIR} EXCLUDE_FROM_ALL)
  endif()
else()
  FetchContent_MakeAvailable(libchdr)
endif()

# --- SDL3: windowing, input (gamepads, wheels, sensors), audio, GPU ---------
# Release packages build SDL from source (GT3R_FETCH_SDL) so they don't depend
# on a system or Homebrew SDL; Windows packages use SDL3.dll (GT3R_SDL_SHARED).
option(GT3R_FETCH_SDL "Always build SDL3 from source instead of using an installed one" OFF)
option(GT3R_SDL_SHARED "Build the fetched SDL3 as a shared library" OFF)
# VR headsets (docs/dev/VR.md): SDL_GPU's OpenXR support arrives with SDL 3.6, so these
# builds take SDL from its development branch at a pinned commit (the Quest APK's
# android/fetch-sdl.sh --xr fetches the same one); every other build stays on 3.4.
option(GT3R_XR "OpenXR mode for VR headsets (Meta Quest, PC VR, Linux headsets); needs SDL 3.6 with SDL_GPU OpenXR" OFF)
set(GT3R_SDL_TAG release-3.4.22)
set(GT3R_SDL_SHALLOW TRUE)
if(GT3R_XR)
  set(GT3R_SDL_TAG c17963b8ff64ebd51cbc0bac7389dd48a57c1786) # SDL main, 2026-10-18
  set(GT3R_SDL_SHALLOW FALSE) # a shallow clone has only the branch tip; a pinned commit needs history
  set(GT3R_FETCH_SDL ON)
  set(SDL_GPU_OPENXR ON CACHE BOOL "" FORCE)
endif()
# iOS: an installed SDL3 (Homebrew's) is built for macOS, so the device build always makes its own.
if(IOS)
  set(GT3R_FETCH_SDL ON)
endif()
# NVIDIA DLSS Super Resolution and DLAA (Windows, Vulkan), through NVIDIA Streamline (MIT): its
# DLLs and NVIDIA's nvngx_dlss.dll come from the Streamline SDK, fetched at configure time and
# copied next to the game, never kept in this repository (NVIDIA's DLSS SDK license: docs/dev/DLSS.md).
# The renderer reaches Vulkan's own objects through a patch to SDL, so SDL is built from source.
option(GT3R_DLSS "NVIDIA DLSS (Windows, Vulkan; fetches the NVIDIA Streamline SDK)" OFF)
if(GT3R_DLSS AND NOT WIN32)
  message(WARNING "GT3R_DLSS: Windows only; turned off")
  set(GT3R_DLSS OFF)
endif()
if(GT3R_DLSS)
  set(GT3R_FETCH_SDL ON)
endif()
# AMD FidelityFX Super Resolution 3.1 upscaling (Windows, Vulkan), from AMD's FidelityFX SDK 1.1.4 (MIT): its signed
# amd_fidelityfx_vk.dll, which the game opens at run time through the SDK's C interface (ffx-api), and its headers, fetched
# at configure time and copied next to the game, never kept in this repository. Like DLSS it records into SDL's own
# command buffers through the Vulkan interop patch, so SDL is built from source.
option(GT3R_FSR "AMD FSR 3.1 upscaling (Windows, Vulkan; fetches AMD's FidelityFX SDK)" OFF)
if(GT3R_FSR AND NOT WIN32)
  message(WARNING "GT3R_FSR: Windows only; turned off")
  set(GT3R_FSR OFF)
endif()
if(GT3R_FSR)
  set(GT3R_FETCH_SDL ON)
endif()
# Arm Accuracy Super Resolution (any platform with Vulkan: Android, Linux, Windows), from Arm's generic library 25.06 (MIT):
# its C++ sources and the SPIR-V of its shaders (built by Arm from its HLSL, in its repository) compiled into the game,
# fetched at configure time and never kept in this repository. It records into SDL's command buffers through the Vulkan
# interop patch, so SDL is built from source (Android: android/third_party/SDL must carry the patch).
option(GT3R_ASR "Arm ASR upscaling (Vulkan; fetches Arm's Accuracy Super Resolution generic library)" OFF)
if(GT3R_ASR AND APPLE)
  message(WARNING "GT3R_ASR: Vulkan only; turned off")
  set(GT3R_ASR OFF)
endif()
if(GT3R_ASR)
  set(GT3R_FETCH_SDL ON)
endif()
# Changes to SDL's Vulkan device (any platform with Vulkan; SDL built from source with them): a pipeline cache kept in a
# file between runs (android/sdl-pipeline-cache.patch, the file GpuOptions::pipeline_cache names), the descriptor sets
# of a graphics pipeline kept for the next one of the same layout (sdl-gt3r-descriptors.patch), and the Vulkan objects
# behind SDL's (sdl-gt3r-vulkan-interop.patch) for the ray tracing on the GPU's own ray tracing hardware
# (render/rt_hw.h). Off by default: default builds use the SDL found on the system.
option(GT3R_VULKAN_EXT "SDL built from source with GT3R's Vulkan changes (pipeline cache, descriptor sets, hardware ray queries)" OFF)
if(GT3R_VULKAN_EXT)
  set(GT3R_FETCH_SDL ON)
endif()
if(NOT GT3R_FETCH_SDL)
  find_package(SDL3 CONFIG QUIET)
endif()
if(NOT SDL3_FOUND)
  message(STATUS "Building SDL3 from source")
  set(SDL_SHARED ${GT3R_SDL_SHARED} CACHE BOOL "" FORCE)
  if(GT3R_SDL_SHARED)
    set(SDL_STATIC OFF CACHE BOOL "" FORCE)
  else()
    set(SDL_STATIC ON CACHE BOOL "" FORCE)
  endif()
  set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
  # Our fixes to SDL (cmake/patches; the VR builds' pinned commit has its own copy). A source tree
  # given with FETCHCONTENT_SOURCE_DIR_SDL3 is used as it is.
  find_package(Git REQUIRED)
  set(_sdl_patches sdl-vulkan-amd-fullscreen.patch sdl-haptic-infinite.patch sdl-hidapi-reopen.patch)
  if(GT3R_XR)
    set(_sdl_patches sdl-main-vulkan-amd-fullscreen.patch sdl-haptic-infinite.patch sdl-hidapi-reopen.patch)
  endif()
  if(GT3R_DLSS OR GT3R_FSR OR GT3R_ASR OR GT3R_VULKAN_EXT)
    list(APPEND _sdl_patches sdl-gt3r-vulkan-interop.patch)
  endif()
  if(GT3R_VULKAN_EXT)
    list(APPEND _sdl_patches ../../android/sdl-pipeline-cache.patch sdl-gt3r-descriptors.patch sdl-gt3r-ray-query.patch)
  endif()
  set(GT3R_SDL_PATCH PATCH_COMMAND)
  foreach(_sdl_patch IN LISTS _sdl_patches) # (a command each: PATCHES' own semicolons wouldn't survive here)
    list(APPEND GT3R_SDL_PATCH COMMAND "${CMAKE_COMMAND}" "-DGIT=${GIT_EXECUTABLE}"
        "-DPATCHES=${CMAKE_CURRENT_LIST_DIR}/patches/${_sdl_patch}"
        -P "${CMAKE_CURRENT_LIST_DIR}/ApplyPatches.cmake")
  endforeach()
  list(REMOVE_AT GT3R_SDL_PATCH 1) # the first COMMAND: PATCH_COMMAND starts it
  FetchContent_Declare(SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG ${GT3R_SDL_TAG}
    GIT_SHALLOW ${GT3R_SDL_SHALLOW}
    ${GT3R_SDL_PATCH})
  FetchContent_MakeAvailable(SDL3)
  if(GT3R_LIBTOOL_QUIET AND TARGET SDL3-static)
    set_target_properties(SDL3-static PROPERTIES STATIC_LIBRARY_OPTIONS ${GT3R_LIBTOOL_QUIET})
  endif()
endif()
if(GT3R_DLSS)
  # FETCHCONTENT_SOURCE_DIR_STREAMLINE: an SDK already unpacked (its bin/x64 and include).
  set(_sl_timestamp)
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    set(_sl_timestamp DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  endif()
  FetchContent_Declare(streamline
    URL https://github.com/NVIDIA-RTX/Streamline/releases/download/v2.14.16/streamline-sdk-v2.14.16.zip
    URL_HASH SHA256=32041e51db0cab709a271b72a352281b690c2abbd669a827809401a5dd23956b
    ${_sl_timestamp}
    SOURCE_SUBDIR none) # (headers and DLLs only: nothing to build)
  FetchContent_MakeAvailable(streamline)
  set(GT3R_STREAMLINE_INCLUDE_DIR ${streamline_SOURCE_DIR}/include)
  # The loader, its common plugin, the DLSS plugin and NVIDIA's DLSS; frame generation's and Reflex's; their licenses.
  set(GT3R_DLSS_FILES)
  foreach(f sl.interposer.dll sl.common.dll sl.dlss.dll nvngx_dlss.dll nvngx_dlss.license.txt
                 sl.dlss_g.dll nvngx_dlssg.dll sl.reflex.dll sl.pcl.dll NvLowLatencyVk.dll reflex.license.txt)
    if(NOT EXISTS ${streamline_SOURCE_DIR}/bin/x64/${f})
      message(FATAL_ERROR "GT3R_DLSS: ${streamline_SOURCE_DIR}/bin/x64/${f} is missing")
    endif()
    list(APPEND GT3R_DLSS_FILES ${streamline_SOURCE_DIR}/bin/x64/${f})
  endforeach()
  configure_file(${streamline_SOURCE_DIR}/license.txt ${CMAKE_BINARY_DIR}/streamline.license.txt COPYONLY)
  list(APPEND GT3R_DLSS_FILES ${CMAKE_BINARY_DIR}/streamline.license.txt)
  # Only src/render/dlss.cpp sees Streamline (and the definition), so turning DLSS on or off rebuilds that file alone.
  # (As the source lists name it: GT4's lists the engine's files under GT3R_DIR as given, whose letter case CMake keeps,
  # while the list directory takes the disk's, as for rt_hw.cpp below.)
  if(DEFINED GT3R_DIR)
    set(_dlss_cpp ${GT3R_DIR}/src/render/dlss.cpp)
  else()
    cmake_path(SET _dlss_cpp NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../src/render/dlss.cpp")
  endif()
  set_source_files_properties(${_dlss_cpp} PROPERTIES COMPILE_DEFINITIONS GT3R_DLSS=1
                              INCLUDE_DIRECTORIES "${GT3R_STREAMLINE_INCLUDE_DIR};${sdl3_SOURCE_DIR}/src/video/khronos")
endif()
if(GT3R_FSR)
  # FETCHCONTENT_SOURCE_DIR_FIDELITYFX: the SDK already unpacked (at least its PrebuiltSignedDLL, ffx-api/include and
  # sdk/LICENSE.txt). The release archive is large (450 MB, mostly the samples' media): keep one unpacked copy.
  set(_ffx_timestamp)
  if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
    set(_ffx_timestamp DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  endif()
  FetchContent_Declare(fidelityfx
    URL https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/releases/download/v1.1.4/FidelityFX-SDK-v1.1.4.zip
    URL_HASH SHA256=0216556bfb0e243cec30004a2a98d38f4e3f7406cb7938e3c1b85c758e95d952
    ${_ffx_timestamp}
    SOURCE_SUBDIR none) # (headers and the signed DLL only: nothing to build)
  FetchContent_MakeAvailable(fidelityfx)
  set(GT3R_FFX_INCLUDE_DIR ${fidelityfx_SOURCE_DIR}/ffx-api/include)
  foreach(f PrebuiltSignedDLL/amd_fidelityfx_vk.dll sdk/LICENSE.txt ffx-api/include/ffx_api/ffx_upscale.h)
    if(NOT EXISTS ${fidelityfx_SOURCE_DIR}/${f})
      message(FATAL_ERROR "GT3R_FSR: ${fidelityfx_SOURCE_DIR}/${f} is missing")
    endif()
  endforeach()
  configure_file(${fidelityfx_SOURCE_DIR}/sdk/LICENSE.txt ${CMAKE_BINARY_DIR}/amd_fidelityfx.license.txt COPYONLY)
  set(GT3R_FSR_FILES ${fidelityfx_SOURCE_DIR}/PrebuiltSignedDLL/amd_fidelityfx_vk.dll ${CMAKE_BINARY_DIR}/amd_fidelityfx.license.txt)
  # Only src/render/fsr.cpp sees the SDK's headers (and the definition), so turning FSR on or off rebuilds that file
  # alone. (As the source lists name it, as for dlss.cpp above.)
  if(DEFINED GT3R_DIR)
    set(_fsr_cpp ${GT3R_DIR}/src/render/fsr.cpp)
  else()
    cmake_path(SET _fsr_cpp NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../src/render/fsr.cpp")
  endif()
  set_source_files_properties(${_fsr_cpp} PROPERTIES COMPILE_DEFINITIONS GT3R_FSR=1
                              INCLUDE_DIRECTORIES "${GT3R_FFX_INCLUDE_DIR};${sdl3_SOURCE_DIR}/src/video/khronos")
endif()
if(GT3R_ASR)
  # FETCHCONTENT_SOURCE_DIR_ARM_ASR: a checkout already there (the repository at 25.06).
  FetchContent_Declare(arm_asr
    GIT_REPOSITORY https://github.com/arm/accuracy-super-resolution-generic-library.git
    GIT_TAG 0501f490bd9946a2e1806b5363d7ab8a9a6a5e0a # 25.06
    SOURCE_SUBDIR none) # (its own CMake lists build its tools' shaders: the sources are listed here instead)
  FetchContent_MakeAvailable(arm_asr)
  set(_asr ${arm_asr_SOURCE_DIR})
  # Our fixes to Arm's backend (cmake/patches), applied here so that a tree given with FETCHCONTENT_SOURCE_DIR_ARM_ASR gets
  # them too (each skipped once in): device-local memory found on GPUs where all of it is host-visible (Adreno and Mali
  # under Linux; Arm only allowed it on Android), without which no context is made there; and its barriers made to
  # cover what its passes do (render targets written as colour attachments, reads and storage writes in fragment
  # shaders, a storage image or render target used twice in a row, neighbours read across passes: no BY_REGION), whose
  # gaps showed as passing colour faults on Qualcomm's driver.
  find_package(Git REQUIRED)
  execute_process(COMMAND "${CMAKE_COMMAND}" "-DGIT=${GIT_EXECUTABLE}"
                  "-DPATCHES=${CMAKE_CURRENT_LIST_DIR}/patches/arm-asr-unified-memory.patch;${CMAKE_CURRENT_LIST_DIR}/patches/arm-asr-sync.patch"
                  -P "${CMAKE_CURRENT_LIST_DIR}/ApplyPatches.cmake"
                  WORKING_DIRECTORY ${_asr} RESULT_VARIABLE _asr_patch_failed)
  if(_asr_patch_failed)
    message(FATAL_ERROR "GT3R_ASR: could not patch ${_asr}")
  endif()
  foreach(f LICENSES/MIT.txt src/backends/vk/ffxm_vk.cpp src/backends/shared/blob_accessors/prebuilt_shaders/ffxm_fsr2_vs_16bit_permutations.h)
    if(NOT EXISTS ${_asr}/${f})
      message(FATAL_ERROR "GT3R_ASR: ${_asr}/${f} is missing")
    endif()
  endforeach()
  if(DEFINED GT3R_DIR)
    set(_asr_engine_src ${GT3R_DIR}/src)
  else()
    cmake_path(SET _asr_engine_src NORMALIZE "${CMAKE_CURRENT_LIST_DIR}/../src")
  endif()
  # Arm's core (FSR 2's host side) and its Vulkan backend with the prebuilt shaders, as one static library. The backend
  # calls a few Vulkan functions by name: render/asr_vk_loader.h, included first, makes them pointers render/asr.cpp
  # fills (the game links no Vulkan loader).
  add_library(gt3r_arm_asr STATIC
    ${_asr}/src/shared/ffxm_assert.cpp ${_asr}/src/shared/ffxm_object_management.cpp
    ${_asr}/src/components/fsr2/ffxm_fsr2.cpp
    ${_asr}/src/backends/vk/ffxm_vk.cpp ${_asr}/src/backends/vk/ffxm_hash.cpp
    ${_asr}/src/backends/shared/ffxm_shader_blobs.cpp ${_asr}/src/backends/shared/blob_accessors/ffxm_fsr2_shaderblobs.cpp)
  set(GT3R_ASR_INCLUDE_DIRS ${_asr}/include ${_asr}/include/host ${sdl3_SOURCE_DIR}/src/video/khronos)
  target_include_directories(gt3r_arm_asr SYSTEM PRIVATE ${_asr} ${GT3R_ASR_INCLUDE_DIRS} ${_asr}/include/host/backends/vk
    ${_asr}/include/gpu ${_asr}/src/components ${_asr}/src/components/fsr2 ${_asr}/src/backends/shared
    ${_asr}/src/backends/vk ${_asr}/src/backends/shared/blob_accessors/prebuilt_shaders ${_asr_engine_src})
  target_compile_features(gt3r_arm_asr PRIVATE cxx_std_20)
  target_compile_definitions(gt3r_arm_asr PRIVATE FFXM_FSR) # (its shader blobs' accessors)
  set_source_files_properties(${_asr}/src/backends/vk/ffxm_vk.cpp PROPERTIES
    COMPILE_OPTIONS "-include;${_asr_engine_src}/render/asr_vk_loader.h")
  if(NOT MSVC)
    # (Third-party code: no warnings. Its wide-string calls need <cwchar>, which MSVC and MinGW bring in through other
    # headers and Linux's libstdc++ does not.)
    target_compile_options(gt3r_arm_asr PRIVATE -w "SHELL:-include cwchar")
  endif()
  configure_file(${_asr}/LICENSES/MIT.txt ${CMAKE_BINARY_DIR}/arm_asr.license.txt COPYONLY)
  # Only src/render/asr.cpp sees Arm's headers (and the definition), so turning ASR on or off rebuilds that file alone.
  # (As the source lists name it, as for dlss.cpp above.) The engine's library links gt3r_arm_asr (CMakeLists.txt).
  set_source_files_properties(${_asr_engine_src}/render/asr.cpp PROPERTIES COMPILE_DEFINITIONS GT3R_ASR=1
                              INCLUDE_DIRECTORIES "${GT3R_ASR_INCLUDE_DIRS};${_asr_engine_src}")
endif()
if(GT3R_VULKAN_EXT)
  # Only src/render/rt_hw.cpp sees the Vulkan headers (SDL's) and the definition, so turning it on or off rebuilds that
  # file alone.
  # (As the source lists name it: GT4's lists the engine's files under GT3R_DIR as given, whose letter case CMake keeps,
  # while the list directory takes the disk's.)
  if(DEFINED GT3R_DIR)
    set(_rt_hw_cpp ${GT3R_DIR}/src/render/rt_hw.cpp)
  else()
    get_filename_component(_rt_hw_cpp ${CMAKE_CURRENT_LIST_DIR}/../src/render/rt_hw.cpp ABSOLUTE)
  endif()
  set_source_files_properties(${_rt_hw_cpp} PROPERTIES COMPILE_DEFINITIONS GT3R_VULKAN_EXT=1
                              INCLUDE_DIRECTORIES "${sdl3_SOURCE_DIR}/src/video/khronos")
endif()
# The GPU's time per pass (render/gpu_timing.h, GT3R_GPU_TIMING=1) wherever SDL is built from source with
# sdl-gt3r-vulkan-interop.patch: GT3R_VULKAN_EXT, GT3R_DLSS and GT3R_ASR builds, and the Android builds (android/fetch-sdl.sh applies
# it). Only that file sees the Vulkan headers.
if((GT3R_VULKAN_EXT OR GT3R_DLSS OR GT3R_ASR OR ANDROID) AND DEFINED sdl3_SOURCE_DIR)
  if(DEFINED GT3R_DIR)
    set(_gpu_timing_cpp ${GT3R_DIR}/src/render/gpu_timing.cpp)
  else()
    get_filename_component(_gpu_timing_cpp ${CMAKE_CURRENT_LIST_DIR}/../src/render/gpu_timing.cpp ABSOLUTE)
  endif()
  set_source_files_properties(${_gpu_timing_cpp} PROPERTIES COMPILE_DEFINITIONS GT3R_GPU_TIMING=1
                              INCLUDE_DIRECTORIES "${sdl3_SOURCE_DIR}/src/video/khronos")
endif()
if(GT3R_XR)
  # The OpenXR headers SDL builds against (it vendors them; they are not installed).
  if(NOT EXISTS ${sdl3_SOURCE_DIR}/include/SDL3/SDL_openxr.h OR
     NOT EXISTS ${sdl3_SOURCE_DIR}/src/video/khronos/openxr/openxr.h)
    message(FATAL_ERROR "GT3R_XR needs SDL 3.6 with OpenXR (got ${sdl3_SOURCE_DIR}); "
                        "on Android run android/fetch-sdl.sh --xr")
  endif()
  set(GT3R_OPENXR_INCLUDE_DIR ${sdl3_SOURCE_DIR}/src/video/khronos)
  # Windows: the Khronos OpenXR loader, which SDL opens when the game starts (no loader, no
  # headset: the window); it ships next to gt3r.exe. Keep it at the OpenXR version of the headers
  # SDL builds with, like the Quest APK's (android/app/build.gradle). Its NuGet package is a zip.
  if(WIN32)
    set(_openxr ${CMAKE_BINARY_DIR}/_deps/openxr_loader)
    file(DOWNLOAD https://github.com/KhronosGroup/OpenXR-SDK/releases/download/release-1.1.65/OpenXR.Loader.1.1.65.nupkg
         ${_openxr}/loader.zip
         EXPECTED_HASH SHA256=05638c526f07ba3a5f1084bbc3308d654d5167f844ffa1e35515325cb72e0c34)
    file(ARCHIVE_EXTRACT INPUT ${_openxr}/loader.zip DESTINATION ${_openxr}
         PATTERNS native/x64/release/bin/openxr_loader.dll)
    set(GT3R_OPENXR_LOADER ${_openxr}/native/x64/release/bin/openxr_loader.dll)
  elseif(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # Linux (the Steam Frame, PC VR on Linux): the same loader built from Khronos's source, as
    # libopenxr_loader.so.1 (the name SDL opens) in the package's lib/, which the game's run path
    # names ($ORIGIN/../lib, CMakeLists.txt). Distributions' own loaders are often older than the
    # headers SDL builds with.
    include(ExternalProject)
    set(_openxr_build ${CMAKE_BINARY_DIR}/_deps/openxr_loader-build)
    set(_openxr_timestamp)
    if(CMAKE_VERSION VERSION_GREATER_EQUAL 3.24)
      set(_openxr_timestamp DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
    endif()
    ExternalProject_Add(openxr_loader_build
      URL https://github.com/KhronosGroup/OpenXR-SDK/archive/refs/tags/release-1.1.65.tar.gz
      URL_HASH SHA256=27aa797baf680c5f836b6138e78e59e2f72d6becfef6d4587ed9a57756d6d3b3
      ${_openxr_timestamp}
      SOURCE_DIR ${CMAKE_BINARY_DIR}/_deps/openxr_loader-src
      BINARY_DIR ${_openxr_build}
      CMAKE_ARGS -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_COMPILER=${CMAKE_C_COMPILER} -DCMAKE_CXX_COMPILER=${CMAKE_CXX_COMPILER}
                 -DBUILD_TESTS=OFF -DBUILD_API_LAYERS=OFF -DBUILD_CONFORMANCE_TESTS=OFF -DDYNAMIC_LOADER=ON
                 -DBUILD_WITH_WAYLAND_HEADERS=OFF -DBUILD_WITH_XCB_HEADERS=OFF
      BUILD_COMMAND ${CMAKE_COMMAND} --build ${_openxr_build} --config Release --target openxr_loader
      INSTALL_COMMAND ""
      BUILD_BYPRODUCTS ${_openxr_build}/src/loader/libopenxr_loader.so.1.1.65)
    set(GT3R_OPENXR_LOADER ${_openxr_build}/src/loader/libopenxr_loader.so.1.1.65)
    set(GT3R_OPENXR_LOADER_DIR ${_openxr_build}/src/loader)
  endif()
endif()

# --- zlib: GT3 stores compressed files as gzip / raw deflate ---------------
find_package(ZLIB QUIET)
if(NOT ZLIB_FOUND)
  message(STATUS "zlib not found on system; fetching")
  set(SKIP_INSTALL_ALL ON) # a static zlib is linked in; don't install its files into packages
  # zlib's example programs register CTest tests ("example", "minigzip") that our build never
  # builds, so ctest reported them as failed ("Not Run") on Windows CI.
  set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(zlib
    GIT_REPOSITORY https://github.com/madler/zlib.git
    GIT_TAG v1.3.1
    GIT_SHALLOW TRUE)
  FetchContent_MakeAvailable(zlib)
  add_library(ZLIB::ZLIB ALIAS zlibstatic)
  target_include_directories(zlibstatic INTERFACE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
endif()

# --- astcenc: Arm's ASTC encoder (Apache-2.0, third_party/astcenc) ------------
# [video] texture_compression on GPUs that read ASTC (phones, tablets, Apple): the models' textures encoded at load
# (render/block_compress.cpp). The library's sources only, built once for both block sizes the game uses (6x6 the
# largest: ASTCENC_BLOCK_MAX_TEXELS keeps the context's tables that small). Its SIMD is the compiler's target's
# (SSE2 on x86-64, NEON on arm64).
if(NOT TARGET gt3r_astcenc)
  file(GLOB _gt3r_astcenc_sources CONFIGURE_DEPENDS ${CMAKE_CURRENT_LIST_DIR}/../third_party/astcenc/astcenc_*.cpp)
  add_library(gt3r_astcenc STATIC ${_gt3r_astcenc_sources})
  target_include_directories(gt3r_astcenc SYSTEM PUBLIC ${CMAKE_CURRENT_LIST_DIR}/../third_party/astcenc)
  target_compile_definitions(gt3r_astcenc PUBLIC ASTCENC_BLOCK_MAX_TEXELS=36)
  set_target_properties(gt3r_astcenc PROPERTIES CXX_STANDARD 17 POSITION_INDEPENDENT_CODE ON)
  if(MSVC)
    target_compile_options(gt3r_astcenc PRIVATE /W0)
  else()
    target_compile_options(gt3r_astcenc PRIVATE -w -O3)
  endif()
  if(GT3R_LIBTOOL_QUIET)
    set_target_properties(gt3r_astcenc PROPERTIES STATIC_LIBRARY_OPTIONS ${GT3R_LIBTOOL_QUIET})
  endif()
endif()
