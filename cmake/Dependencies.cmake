# Third-party dependencies. A system/package-manager install is preferred;
# otherwise the dependency is fetched and built from source so that Windows,
# Linux, macOS and Android builds all work without manual setup.

include(FetchContent)

# Overlay mods. Build the interpreter and selected libraries from the same source on every platform.
# No CLI, dynamic module loader, io, os, coroutine or debug libraries.
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(lua
  URL https://www.lua.org/ftp/lua-5.5.1.tar.gz
  URL_HASH SHA256=1c4b4068d67061f2a2231ad2b5422e77acea1487ea9890f6320af614f4373dce)
FetchContent_MakeAvailable(lua)
set(_lua_sources lapi lauxlib lbaselib lcode lctype ldebug ldo ldump lfunc lgc llex lmathlib
    lmem lobject lopcodes lparser lstate lstring ltable ltm lundump lvm lzio)
list(TRANSFORM _lua_sources APPEND ".c")
list(TRANSFORM _lua_sources PREPEND "${lua_SOURCE_DIR}/src/")
add_library(gt3r_lua STATIC ${_lua_sources})
set_target_properties(gt3r_lua PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(gt3r_lua SYSTEM PUBLIC "${lua_SOURCE_DIR}/src")

# --- zstd: suspend-checkpoint compression (and libchdr CD images) ----------
# Build the full upstream static library before libchdr. libchdr vendors only
# zstd's decoder as a target also named `zstd`; exposing libzstd_static under
# that name first makes both users share one complete implementation.
set(ZSTD_BUILD_STATIC ON CACHE BOOL "" FORCE)
set(ZSTD_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_PROGRAMS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_CONTRIB OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DICTBUILDER OFF CACHE BOOL "" FORCE)
set(ZSTD_BUILD_DEPRECATED OFF CACHE BOOL "" FORCE)
set(ZSTD_LEGACY_SUPPORT OFF CACHE BOOL "" FORCE)
set(ZSTD_MULTITHREAD_SUPPORT OFF CACHE BOOL "" FORCE)
FetchContent_Declare(zstd_upstream
  GIT_REPOSITORY https://github.com/facebook/zstd.git
  GIT_TAG v1.5.7
  GIT_SHALLOW TRUE
  SOURCE_SUBDIR build/cmake
  EXCLUDE_FROM_ALL)
if(CMAKE_VERSION VERSION_LESS 3.28)
  # FetchContent's EXCLUDE_FROM_ALL option was added in 3.28.
  FetchContent_GetProperties(zstd_upstream)
  if(NOT zstd_upstream_POPULATED)
    FetchContent_Populate(zstd_upstream)
    add_subdirectory(${zstd_upstream_SOURCE_DIR}/build/cmake ${zstd_upstream_BINARY_DIR} EXCLUDE_FROM_ALL)
  endif()
else()
  FetchContent_MakeAvailable(zstd_upstream)
endif()
if(TARGET libzstd_static AND NOT TARGET zstd)
  add_library(zstd ALIAS libzstd_static)
endif()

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
  list(APPEND _sdl_patches sdl-vulkan-compute-sampling.patch)
  set(GT3R_SDL_PATCH PATCH_COMMAND)
  if(APPLE)
    list(APPEND _sdl_patches sdl-metal-invariance.patch)
  endif()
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
# GTCRS1 hashes the actual PNG bytes. Use the same encoder as the original
# Windows builds even when the system's zlib is a compatible implementation
# with a different deflater. Other codecs keep the system library.
set(_zlib_source_only)
if(ZLIB_FOUND)
  set(_zlib_source_only SOURCE_SUBDIR source-only) # populate without adding upstream targets
else()
  set(SKIP_INSTALL_ALL ON)
  set(ZLIB_BUILD_EXAMPLES OFF CACHE BOOL "" FORCE)
endif()
FetchContent_Declare(zlib
  GIT_REPOSITORY https://github.com/madler/zlib.git
  GIT_TAG v1.3.1
  GIT_SHALLOW TRUE
  ${_zlib_source_only})
FetchContent_MakeAvailable(zlib)

add_library(gt3r_course_deflate STATIC "${CMAKE_CURRENT_LIST_DIR}/../src/base/course_deflate.cc")
target_include_directories(gt3r_course_deflate PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src")
set_target_properties(gt3r_course_deflate PROPERTIES POSITION_INDEPENDENT_CODE ON)
if(ZLIB_FOUND)
  # Keep the private encoder's symbols separate from libz, including on Android.
  # Z_PREFIX leaves z_errmsg unchanged, which collides with static zlib-ng.
  target_compile_definitions(gt3r_course_deflate PRIVATE Z_PREFIX z_errmsg=gt3r_course_z_errmsg)
  target_include_directories(gt3r_course_deflate PRIVATE "${zlib_SOURCE_DIR}")
  foreach(_file adler32 compress crc32 deflate trees zutil)
    target_sources(gt3r_course_deflate PRIVATE "${zlib_SOURCE_DIR}/${_file}.c")
  endforeach()
else()
  add_library(ZLIB::ZLIB ALIAS zlibstatic)
  target_include_directories(zlibstatic INTERFACE ${zlib_SOURCE_DIR} ${zlib_BINARY_DIR})
  target_link_libraries(gt3r_course_deflate PRIVATE zlibstatic)
endif()

# --- glslang + SPIRV-Cross: shader mods (src/render/shader_compiler.*) -----
# A mod's GLSL post-process passes are compiled when the game loads them: glslang to SPIR-V
# (Vulkan), SPIRV-Cross from that to MSL (Metal) and GLSL ES (OpenGL ES). Off: shader mods are
# listed but not drawn. gt3r_shader_mods links them and defines GT3R_SHADER_MODS for the engine.
if(EMSCRIPTEN)
  set(_gt3r_shader_mods_default OFF)
else()
  set(_gt3r_shader_mods_default ON)
endif()
option(GT3R_SHADER_MODS "Compile shader mods' GLSL at runtime (glslang, SPIRV-Cross)" ${_gt3r_shader_mods_default})
if(GT3R_SHADER_MODS AND NOT TARGET gt3r_shader_mods)
  set(ENABLE_OPT OFF CACHE BOOL "" FORCE)                 # no SPIRV-Tools optimizer
  set(ENABLE_HLSL OFF CACHE BOOL "" FORCE)
  set(ENABLE_GLSLANG_BINARIES OFF CACHE BOOL "" FORCE)
  set(ENABLE_SPVREMAPPER OFF CACHE BOOL "" FORCE)
  set(ENABLE_CTEST OFF CACHE BOOL "" FORCE)
  set(GLSLANG_TESTS OFF CACHE BOOL "" FORCE)
  set(GLSLANG_ENABLE_INSTALL OFF CACHE BOOL "" FORCE)
  set(BUILD_EXTERNAL OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(glslang
    GIT_REPOSITORY https://github.com/KhronosGroup/glslang.git
    GIT_TAG 16.6.0
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  set(SPIRV_CROSS_CLI OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_ENABLE_TESTS OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_ENABLE_HLSL OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_ENABLE_CPP OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_ENABLE_REFLECT OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_ENABLE_C_API OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_ENABLE_UTIL OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_SHARED OFF CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_STATIC ON CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_SKIP_INSTALL ON CACHE BOOL "" FORCE)
  set(SPIRV_CROSS_EXCEPTIONS_TO_ASSERTIONS OFF CACHE BOOL "" FORCE)
  FetchContent_Declare(spirv_cross
    GIT_REPOSITORY https://github.com/KhronosGroup/SPIRV-Cross.git
    GIT_TAG vulkan-sdk-1.4.363.0
    GIT_SHALLOW TRUE
    EXCLUDE_FROM_ALL)
  if(CMAKE_VERSION VERSION_LESS 3.28)
    foreach(_dep glslang spirv_cross)
      FetchContent_GetProperties(${_dep})
      if(NOT ${_dep}_POPULATED)
        FetchContent_Populate(${_dep})
        add_subdirectory(${${_dep}_SOURCE_DIR} ${${_dep}_BINARY_DIR} EXCLUDE_FROM_ALL)
      endif()
    endforeach()
  else()
    FetchContent_MakeAvailable(glslang spirv_cross)
  endif()
  add_library(gt3r_shader_mods INTERFACE)
  target_link_libraries(gt3r_shader_mods INTERFACE glslang glslang-default-resource-limits
    spirv-cross-msl spirv-cross-glsl spirv-cross-core)
  target_include_directories(gt3r_shader_mods SYSTEM INTERFACE ${glslang_SOURCE_DIR} ${spirv_cross_SOURCE_DIR})
  target_compile_definitions(gt3r_shader_mods INTERFACE GT3R_SHADER_MODS=1)
endif()

# Use the OS TLS stack and trust store. Linux packages use the system libcurl.
function(gt3r_enable_gamebanana target)
  if(APPLE)
    target_sources(${target} PRIVATE "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/net/gamebanana_apple.mm")
  elseif(WIN32)
    target_link_libraries(${target} PRIVATE winhttp)
  elseif(NOT ANDROID)
    find_package(CURL REQUIRED)
    target_link_libraries(${target} PRIVATE CURL::libcurl)
  endif()
endfunction()
