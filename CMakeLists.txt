cmake_minimum_required(VERSION 3.21)
project(GT3Revisited VERSION 0.12.1 LANGUAGES C CXX)

# GT3 Revisited: an open reimplementation of the Gran Turismo 3 engine.
# No game data is part of this project; everything is read at runtime from
# the user's own disc image.

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(GT3R_BUILD_TOOLS "Build the gt3tool command line utility" ON)
option(GT3R_BUILD_TESTS "Build unit tests" ON)
option(GT3R_PROGRAM_TOOLS "Developer-only gt3tool commands" OFF)

if(IOS)
  # The warnings are the flags below, as on every platform, not Xcode's iOS defaults on top
  # (-Wshorten-64-to-32).
  set(CMAKE_XCODE_ATTRIBUTE_GCC_WARN_64_TO_32_BIT_CONVERSION NO)
  # Xcode's libtool notes every file that compiles to nothing without its option (src/xr without
  # GT3R_XR, SDL's other platforms); the static libraries pass this (gt3r_engine, SDL3-static).
  # Other generators archive with ar, which has no such option.
  if(CMAKE_GENERATOR STREQUAL "Xcode")
    set(GT3R_LIBTOOL_QUIET -no_warning_for_no_symbols)
  endif()
endif()

# Enable the Metal memory probe's language before SDL configures its Apple backends.
if(APPLE)
  enable_language(OBJCXX)
endif()
# MSVC: /utf-8 before the dependencies are added: a fetched project's precompiled header includes the
# checkout's path, and MSVC reads a source file in the ANSI code page, so a path with non-ASCII
# characters (in a user's name) would be mangled and the header not found.
if(MSVC)
  add_compile_options(/utf-8)
endif()
include(cmake/Dependencies.cmake)
include(cmake/RetroAchievements.cmake)

# ccache cannot safely reuse these precompiled headers with its default checks.
# Keep upstream defaults for uncached builds, including release packages.
if(CMAKE_C_COMPILER_LAUNCHER MATCHES [[(^|[/\\])ccache(\.exe)?(;|$)]])
  foreach(_sdl_target SDL3-static SDL3-shared)
    if(TARGET ${_sdl_target} AND NOT SDL3_FOUND)
      set_property(TARGET ${_sdl_target} PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
    endif()
  endforeach()
endif()
if(TARGET glslang AND CMAKE_CXX_COMPILER_LAUNCHER MATCHES [[(^|[/\\])ccache(\.exe)?(;|$)]])
  set_property(TARGET glslang PROPERTY DISABLE_PRECOMPILE_HEADERS ON)
  # The generated parser uses relative #line names. ccache resolves them from
  # Ninja's working directory. Track the real inputs there without editing them.
  if(CMAKE_GENERATOR MATCHES "^Ninja")
    foreach(_parser_file glslang.y glslang_tab.cpp glslang_tab.cpp.h)
      configure_file("${glslang_SOURCE_DIR}/glslang/MachineIndependent/${_parser_file}"
                     "${CMAKE_BINARY_DIR}/MachineIndependent/${_parser_file}" COPYONLY)
    endforeach()
  endif()
endif()

if(MSVC)
  add_compile_options(/W4 /permissive-)
  # /MP: Visual Studio's MSBuild compiles a project's files one at a time without it. (Ninja runs one compiler per
  # file, and ccache caches no /MP compile.)
  if(CMAKE_GENERATOR MATCHES "Visual Studio")
    add_compile_options(/MP)
  endif()
  # fopen/getenv/localtime/sscanf are used portably; silence MSVC's "_s" suggestions.
  add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
  add_compile_options(-Wall -Wextra -Wno-unused-parameter)
endif()

# ---------------------------------------------------------------------------
# Engine library: everything that is not the executable entry point.
# ---------------------------------------------------------------------------
# Engine sources are picked up per directory so parallel work never has to
# edit this file: put new code under src/<area>/ (anything except src/app).
file(GLOB_RECURSE GT3R_ENGINE_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/*.cpp)
list(FILTER GT3R_ENGINE_SOURCES EXCLUDE REGEX "/src/app/")
add_library(gt3r_engine STATIC ${GT3R_ENGINE_SOURCES} third_party/monocypher/monocypher.c)
gt3r_add_achievements(gt3r_engine)
target_include_directories(gt3r_engine PUBLIC src)
gt3r_enable_gamebanana(gt3r_engine)
target_link_libraries(gt3r_engine PUBLIC SDL3::SDL3 ZLIB::ZLIB libzstd_static chdr-static PRIVATE gt3r_lua gt3r_course_deflate)
if(TARGET gt3r_shader_mods)
  target_link_libraries(gt3r_engine PUBLIC gt3r_shader_mods) # shader mods (cmake/Dependencies.cmake)
endif()
if(GT3R_LIBTOOL_QUIET)
  set_target_properties(gt3r_engine PROPERTIES STATIC_LIBRARY_OPTIONS ${GT3R_LIBTOOL_QUIET})
endif()
if(ANDROID)
  target_link_libraries(gt3r_engine PUBLIC mediandk) # formats/mp4_writer.cpp (MediaCodec, MediaMuxer)
endif()
if(APPLE)
  target_sources(gt3r_engine PRIVATE src/platform/memory_metal.mm)
  target_link_libraries(gt3r_engine PRIVATE "-framework Metal" "-framework Foundation")
  target_link_libraries(gt3r_engine PUBLIC objc) # platform/mac_layer.cpp, mac_dialog.cpp, ios_files.cpp
endif()
if(APPLE AND NOT IOS)
  # formats/mp4_writer.cpp: the video export's MP4 (AVAssetWriter).
  target_link_libraries(gt3r_engine PUBLIC "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
    "-framework CoreFoundation")
endif()
if(IOS)
  target_link_libraries(gt3r_engine PUBLIC "-framework UniformTypeIdentifiers") # ios_files.cpp (UTType)
endif()
# VR headsets (src/xr, docs/dev/VR.md). The code compiles to nothing without GT3R_XR.
if(GT3R_XR)
  target_compile_definitions(gt3r_engine PUBLIC GT3R_XR=1)
  target_include_directories(gt3r_engine SYSTEM PUBLIC ${GT3R_OPENXR_INCLUDE_DIR})
endif()
# Online play (src/net): Winsock on Windows. The video export's MP4 (formats/mp4_writer.cpp):
# Media Foundation.
if(WIN32)
  target_link_libraries(gt3r_engine PUBLIC ws2_32 mfplat mfreadwrite mfuuid ole32 advapi32 dxgi psapi)
endif()
# The OpenGL ES 3.0 renderer (src/render/gpu_gles.*, docs/dev/RENDERING.md "OpenGL ES"): the
# fallback for PCs whose GPU SDL_GPU has no backend for (no Vulkan). It compiles to nothing
# without GT3R_GLES.
if(WIN32 OR (UNIX AND NOT APPLE AND NOT ANDROID))
  set(_gt3r_gles_default ON)
else()
  set(_gt3r_gles_default OFF)
endif()
option(GT3R_GLES "OpenGL ES 3.0 fallback renderer" ${_gt3r_gles_default})
if(GT3R_GLES)
  target_compile_definitions(gt3r_engine PUBLIC GT3R_GLES=1)
  target_include_directories(gt3r_engine SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/khronos)
endif()

# The game's version: project(... VERSION) above, or GT3R_VERSION_NUMBER below. gt3r_version.h
# (generated) feeds the window / app metadata, the main menu, the online version
# checks (docs/dev/ONLINE.md "Versions and updates") and the macOS bundle; Android's
# build.gradle reads the same line. A local build may add a suffix
# (-DGT3R_VERSION_SUFFIX=-dev): it still counts as x.y.z for online play, but shows the
# update notice once a release of x.y.z or later exists.
set(GT3R_VERSION_SUFFIX "" CACHE STRING "Suffix for local builds, e.g. -dev (empty for releases)")
if(NOT GT3R_VERSION_SUFFIX STREQUAL "" AND NOT GT3R_VERSION_SUFFIX MATCHES "^-[A-Za-z0-9.]+$")
  message(FATAL_ERROR "GT3R_VERSION_SUFFIX must look like -dev (got '${GT3R_VERSION_SUFFIX}')")
endif()
# A nightly is the next release's x.y.z (tools/release/nightly-version.sh), without a change to this file.
set(GT3R_VERSION_NUMBER "" CACHE STRING "x.y.z instead of project()'s (nightly builds; empty: project()'s)")
if(GT3R_VERSION_NUMBER MATCHES "^([0-9]+)\\.([0-9]+)\\.([0-9]+)$")
  set(PROJECT_VERSION ${GT3R_VERSION_NUMBER})
  set(PROJECT_VERSION_MAJOR ${CMAKE_MATCH_1})
  set(PROJECT_VERSION_MINOR ${CMAKE_MATCH_2})
  set(PROJECT_VERSION_PATCH ${CMAKE_MATCH_3})
elseif(NOT GT3R_VERSION_NUMBER STREQUAL "")
  message(FATAL_ERROR "GT3R_VERSION_NUMBER must be x.y.z (got '${GT3R_VERSION_NUMBER}')")
endif()
set(GT3R_VERSION "${PROJECT_VERSION}${GT3R_VERSION_SUFFIX}")
configure_file(${CMAKE_SOURCE_DIR}/cmake/gt3r_version.h.in ${CMAKE_BINARY_DIR}/generated/gt3r_version.h @ONLY)
target_include_directories(gt3r_engine PUBLIC ${CMAKE_BINARY_DIR}/generated)

# The source, commit and compiler of this build (src/base/build_info.h), refreshed on every build.
include(cmake/BuildInfo.cmake)
gt3r_add_build_info(APP_DIR ${CMAKE_SOURCE_DIR} APP_PREFIX GT3R)
target_link_libraries(gt3r_engine PUBLIC gt3r_build_info)

# ---------------------------------------------------------------------------
# Game executable.
# ---------------------------------------------------------------------------
# App sources (screens self-register via GT3R_REGISTER_SCREEN, so they must be
# compiled into the executable rather than the static library).
file(GLOB GT3R_APP_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/src/app/*.cpp)

if(GT3R_BUILD_TESTS AND NOT ANDROID AND NOT IOS)
  # Our screens' text and button prompts (tests/test_button_prompts.cpp), with the embedded fonts; the online lobby and
  # its car, course and CPU pages without a game (tests/test_online_lobby.cpp: they build without the app's App); the replays' scrubbing and timeline
  # (tests/test_replay_scrub.cpp); the video export (tests/test_video_export.cpp).
  set(GT3R_TEST_APP_SOURCES src/app/achievements_ui.cpp src/app/ui.cpp src/app/landscape.cpp src/app/launcher.cpp src/app/vehicle_catalog.cpp src/app/ui_font.cpp src/app/button_prompts.cpp src/app/menu_widgets.cpp
                 src/app/online_lobby.cpp src/app/online_lobby_pages.cpp src/app/course_pages.cpp src/app/lobby_pickers.cpp src/app/opponent_grid.cpp src/app/online_race_ui.cpp src/app/text_keyboard.cpp
                 src/app/mod_browser.cpp src/app/mod_settings_editor.cpp src/app/overlay_draw.cpp src/app/screen_touch_overlay.cpp src/app/replay_timeline.cpp src/app/replay_scrubber.cpp
                 src/app/video_export.cpp src/app/suspend_probe.cpp src/app/suspend_ux.cpp src/app/shader_wait.cpp)
  # Include the same objects directly in both executables, preserving self-registration.
  list(TRANSFORM GT3R_TEST_APP_SOURCES PREPEND "${CMAKE_SOURCE_DIR}/")
  list(REMOVE_ITEM GT3R_APP_SOURCES ${GT3R_TEST_APP_SOURCES})
  add_library(gt3r_test_app OBJECT ${GT3R_TEST_APP_SOURCES})
  target_link_libraries(gt3r_test_app PRIVATE gt3r_engine)
  target_include_directories(gt3r_test_app SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb)
  list(APPEND GT3R_APP_SOURCES $<TARGET_OBJECTS:gt3r_test_app>)
endif()

if(ANDROID)
  # SDL's Android Java glue loads libmain.so.
  add_library(main SHARED ${GT3R_APP_SOURCES})
  set(GT3R_APP_TARGET main)
else()
  add_executable(gt3r ${GT3R_APP_SOURCES})
  set(GT3R_APP_TARGET gt3r)
  if(IOS)
    # iPhone and iPad (docs/dev/PLATFORMS.md "iOS"), with the Xcode generator. Signing is never
    # committed: a device build gets the builder's own team and bundle identifier at configure time.
    # A bundle identifier belongs to the first team that registers it, so the project's own
    # (org.gt3revisited.gt3r) is only used unsigned (CI), never registered by accident.
    set(GT3R_IOS_TEAM "" CACHE STRING "Apple development team ID that signs the iOS app (empty: unsigned)")
    set(GT3R_IOS_BUNDLE_ID "" CACHE STRING "Bundle identifier of a signed iOS build, e.g. com.example.gt3r")
    # Another generator (CI's Ninja check) compiles and links the app unsigned and without its icon:
    # only Xcode signs it and compiles the asset catalog.
    if(NOT CMAKE_GENERATOR STREQUAL "Xcode" AND NOT GT3R_IOS_TEAM STREQUAL "")
      message(FATAL_ERROR "A signed iOS build needs the Xcode generator (-G Xcode)")
    endif()
    if(GT3R_IOS_TEAM STREQUAL "")
      set(_ios_bundle_id org.gt3revisited.gt3r)
      set_target_properties(gt3r PROPERTIES XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)
    elseif(GT3R_IOS_BUNDLE_ID STREQUAL "")
      message(FATAL_ERROR "GT3R_IOS_TEAM is set: also set GT3R_IOS_BUNDLE_ID to an identifier of your own")
    else()
      set(_ios_bundle_id ${GT3R_IOS_BUNDLE_ID})
      set_target_properties(gt3r PROPERTIES
        XCODE_ATTRIBUTE_CODE_SIGN_STYLE Automatic
        XCODE_ATTRIBUTE_DEVELOPMENT_TEAM ${GT3R_IOS_TEAM})
    endif()
    set_target_properties(gt3r PROPERTIES
      MACOSX_BUNDLE TRUE
      MACOSX_BUNDLE_GUI_IDENTIFIER ${_ios_bundle_id}
      MACOSX_BUNDLE_BUNDLE_NAME "GT3 Revisited"
      MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION}
      XCODE_ATTRIBUTE_PRODUCT_BUNDLE_IDENTIFIER ${_ios_bundle_id}
      XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY "1,2") # iPhone, iPad
  elseif(APPLE)
    set_target_properties(gt3r PROPERTIES
      MACOSX_BUNDLE TRUE
      MACOSX_BUNDLE_GUI_IDENTIFIER org.gt3revisited.gt3r
      MACOSX_BUNDLE_BUNDLE_NAME "GT3 Revisited"
      MACOSX_BUNDLE_SHORT_VERSION_STRING ${PROJECT_VERSION})
  elseif(WIN32)
    set_target_properties(gt3r PROPERTIES WIN32_EXECUTABLE TRUE)
  endif()
endif()

target_link_libraries(${GT3R_APP_TARGET} PRIVATE gt3r_engine)
gt3r_check_build_info(${GT3R_APP_TARGET})

# Windows: ANGLE (OpenGL ES on Direct3D 11) for the OpenGL ES renderer, copied next to gt3r.exe
# and packaged with it: libEGL.dll, libGLESv2.dll and LICENSE-ANGLE.txt, built with vcpkg by
# packaging/angle.ps1 as CI's Windows package does. Without it the renderer uses the driver's
# OpenGL ES.
set(GT3R_ANGLE_DIR "" CACHE PATH "Windows: folder with ANGLE's libEGL.dll, libGLESv2.dll and LICENSE-ANGLE.txt")
if(WIN32 AND GT3R_ANGLE_DIR)
  set(GT3R_ANGLE_FILES ${GT3R_ANGLE_DIR}/libEGL.dll ${GT3R_ANGLE_DIR}/libGLESv2.dll)
  foreach(f ${GT3R_ANGLE_FILES} ${GT3R_ANGLE_DIR}/LICENSE-ANGLE.txt)
    if(NOT EXISTS ${f})
      message(FATAL_ERROR "GT3R_ANGLE_DIR: ${f} is missing")
    endif()
  endforeach()
  add_custom_command(TARGET gt3r POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${GT3R_ANGLE_FILES} $<TARGET_FILE_DIR:gt3r>)
endif()

# VR builds' OpenXR loader (cmake/Dependencies.cmake). Windows: next to gt3r.exe. Linux: in the
# package's lib/ (cmake/Packaging.cmake), found by the run path; a build runs with the one it built.
if(GT3R_OPENXR_LOADER AND WIN32)
  add_custom_command(TARGET gt3r POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${GT3R_OPENXR_LOADER} $<TARGET_FILE_DIR:gt3r>)
elseif(GT3R_OPENXR_LOADER)
  add_dependencies(gt3r openxr_loader_build)
  set_target_properties(gt3r PROPERTIES BUILD_RPATH "${GT3R_OPENXR_LOADER_DIR}" INSTALL_RPATH "$ORIGIN/../lib")
endif()

# UI fonts compiled into the executable, rasterised at runtime with stb_truetype
# (public domain): Barlow (SIL OFL 1.1, third_party/fonts/barlow) and the button
# glyphs of PromptFont (SIL OFL 1.1, third_party/fonts/promptfont).
set(GT3R_UI_FONTS
  ${CMAKE_SOURCE_DIR}/third_party/fonts/barlow/BarlowSemiCondensed-Medium.ttf
  ${CMAKE_SOURCE_DIR}/third_party/fonts/barlow/BarlowCondensed-SemiBold.ttf
  ${CMAKE_SOURCE_DIR}/third_party/fonts/promptfont/promptfont.ttf)
set(GT3R_UI_FONT_SRC ${CMAKE_BINARY_DIR}/generated/ui_font_data.cpp)
list(JOIN GT3R_UI_FONTS "|" _ui_font_files)
add_custom_command(OUTPUT ${GT3R_UI_FONT_SRC}
  COMMAND ${CMAKE_COMMAND} -DOUT=${GT3R_UI_FONT_SRC} -DNAMESPACE=gt3r::font_data
          -DNAMES=kBody|kTitle|kPrompt -DFILES=${_ui_font_files}
          -P ${CMAKE_SOURCE_DIR}/cmake/EmbedFiles.cmake
  DEPENDS ${GT3R_UI_FONTS} ${CMAKE_SOURCE_DIR}/cmake/EmbedFiles.cmake
  COMMENT "Embedding UI fonts"
  VERBATIM)
add_library(gt3r_ui_fonts STATIC ${GT3R_UI_FONT_SRC}) # the game and the unit tests
target_link_libraries(${GT3R_APP_TARGET} PRIVATE gt3r_ui_fonts)
target_include_directories(${GT3R_APP_TARGET} SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb)

if(GT3R_BUILD_TOOLS AND NOT ANDROID AND NOT IOS)
  # The online relay server (also builds on its own: tools/gt3r-relay/CMakeLists.txt).
  add_executable(gt3r-relay tools/gt3r-relay/main.cpp src/net/socket.cpp src/net/protocol.cpp
                 src/net/rendezvous.cpp src/net/community_identity.cpp third_party/monocypher/monocypher.c
                 src/net/community_rules.cpp src/net/relay_server.cpp src/net/geoip.cpp)
  target_include_directories(gt3r-relay PRIVATE src)
  find_package(Threads REQUIRED)
  target_link_libraries(gt3r-relay PRIVATE Threads::Threads)
  if(WIN32)
    target_link_libraries(gt3r-relay PRIVATE ws2_32)
  endif()
  file(GLOB GT3TOOL_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tools/gt3tool/*.cpp)
  add_executable(gt3tool ${GT3TOOL_SOURCES})
  target_link_libraries(gt3tool PRIVATE gt3r_engine)
  if(GT3R_PROGRAM_TOOLS)
    target_compile_definitions(gt3tool PRIVATE GT3R_PROGRAM_TOOLS)
  endif()
endif()

# Optional developer tools that are not part of every checkout: any
# tools/<name>/devtool.cmake is included (none of them is needed to build or
# test the game).
if(NOT ANDROID AND NOT IOS)
  file(GLOB GT3R_DEVTOOL_SCRIPTS ${CMAKE_SOURCE_DIR}/tools/*/devtool.cmake)
  foreach(_devtool ${GT3R_DEVTOOL_SCRIPTS})
    include(${_devtool})
  endforeach()
endif()

if(GT3R_BUILD_TESTS AND NOT ANDROID AND NOT IOS)
  enable_testing()
  file(GLOB GT3R_TEST_SOURCES CONFIGURE_DEPENDS ${CMAKE_SOURCE_DIR}/tests/*.cpp)
  add_executable(gt3r_tests ${GT3R_TEST_SOURCES})
  target_link_libraries(gt3r_tests PRIVATE gt3r_engine)
  target_sources(gt3r_tests PRIVATE $<TARGET_OBJECTS:gt3r_test_app>)
  target_link_libraries(gt3r_tests PRIVATE gt3r_ui_fonts)
  target_include_directories(gt3r_tests SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/stb)
  # Only tests that read fixtures need the checkout path in their cache key.
  set_property(SOURCE tests/test_blender_round_trip.cpp tests/test_chd_image.cpp tests/test_launcher.cpp
                      tests/test_mod_cars.cpp tests/test_mod_shaders.cpp tests/test_overlay.cpp tests/test_overlay_course.cpp
               APPEND PROPERTY COMPILE_DEFINITIONS GT3R_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
  # (its shares in processes of their own, one per processor: tests/test_main.cpp)
  add_test(NAME unit COMMAND gt3r_tests -j auto)
  if(GIT_EXECUTABLE)
    add_test(NAME build_info COMMAND ${CMAKE_COMMAND} "-DGIT=${GIT_EXECUTABLE}" -DWORK=${CMAKE_BINARY_DIR}/build_info_test
             -P ${CMAKE_SOURCE_DIR}/tests/cmake/test_build_info.cmake)
  endif()
endif()

# Fuzz targets for untrusted input (downloaded mod cars, network data): tests/fuzz/fuzz.cpp.
# Configure a separate tree with -fsanitize=address,undefined (see the file's header).
option(GT3R_FUZZ "Build the gt3r_fuzz targets" OFF)
option(GT3R_LIBFUZZER "Link gt3r_fuzz with clang's libFuzzer (coverage guided)" OFF)
if(GT3R_FUZZ AND NOT ANDROID AND NOT IOS)
  add_executable(gt3r_fuzz tests/fuzz/fuzz.cpp)
  target_link_libraries(gt3r_fuzz PRIVATE gt3r_engine)
  if(GT3R_LIBFUZZER)
    target_compile_definitions(gt3r_fuzz PRIVATE GT3R_LIBFUZZER)
    target_compile_options(gt3r_fuzz PRIVATE -fsanitize=fuzzer)
    target_link_options(gt3r_fuzz PRIVATE -fsanitize=fuzzer)
  endif()
endif()

# Icons, Info.plist and install rules for release packages.
include(cmake/Packaging.cmake)
