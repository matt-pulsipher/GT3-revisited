# The build information (src/base/build_info.h), for GT3 Revisited and for apps built on its engine:
#
#   gt3r_add_build_info(APP_DIR <source tree> APP_PREFIX <GT3R, GT4R>
#                       [ENGINE_DIR <engine tree> ENGINE_PREFIX GT3R ENGINE_PATH <its submodule path>])
#
# with <PREFIX>_UPSTREAM, the project's own repository, and <PREFIX>_NOTICE_SHA256, the SHA-256 of its
# LICENSE's copyright line, a newline and that address, set for each tree (GT3R's are below). It
# adds the library gt3r_build_info, which defines gt3r::build_info() and which gt3r_engine links.
# ResolveBuildInfo.cmake writes its one source file again on every build, when something changed.
#
#   gt3r_check_build_info(<target>)
#
# fails the build when the program <target> makes doesn't hold it (CheckBuildInfo.cmake).

set(GT3R_BUILD_INFO_DIR ${CMAKE_CURRENT_LIST_DIR})
set(GT3R_UPSTREAM github.com/matt-pulsipher/GT3-revisited)
set(GT3R_NOTICE_SHA256 ae78e3a5911437eece828088ac942a115d8f30d32dbeb5cc6b3d99ce3539aedc)

function(gt3r_add_build_info)
  cmake_parse_arguments(PARSE_ARGV 0 A "" "APP_DIR;APP_PREFIX;ENGINE_DIR;ENGINE_PREFIX;ENGINE_PATH" "")
  find_package(Git QUIET)
  set(_src ${CMAKE_BINARY_DIR}/generated/build_info_data.cpp)
  # What a packager says about a tree without git (the environment works too).
  set(_given)
  foreach(_prefix ${A_APP_PREFIX} ${A_ENGINE_PREFIX})
    if(NOT ${_prefix}_UPSTREAM OR NOT ${_prefix}_NOTICE_SHA256)
      message(FATAL_ERROR "gt3r_add_build_info: ${_prefix}_UPSTREAM and ${_prefix}_NOTICE_SHA256 are not set")
    endif()
    list(APPEND _given "-D${_prefix}_UPSTREAM=${${_prefix}_UPSTREAM}" "-D${_prefix}_NOTICE_SHA256=${${_prefix}_NOTICE_SHA256}")
    foreach(_field REPOSITORY REVISION BRANCH TAG)
      if(DEFINED ${_prefix}_SOURCE_${_field})
        list(APPEND _given "-D${_prefix}_SOURCE_${_field}=${${_prefix}_SOURCE_${_field}}")
      endif()
    endforeach()
  endforeach()
  set(_resolve ${CMAKE_COMMAND} "-DOUT=${_src}" "-DGIT=${GIT_EXECUTABLE}" "-DAPP_DIR=${A_APP_DIR}" -DAPP_PREFIX=${A_APP_PREFIX}
      "-DENGINE_DIR=${A_ENGINE_DIR}" "-DENGINE_PREFIX=${A_ENGINE_PREFIX}" "-DENGINE_PATH=${A_ENGINE_PATH}"
      ${_given} -P ${GT3R_BUILD_INFO_DIR}/ResolveBuildInfo.cmake)
  execute_process(COMMAND ${_resolve} RESULT_VARIABLE _rc) # now too: the file exists, and trouble shows here
  if(NOT _rc EQUAL 0)
    message(FATAL_ERROR "No build information (cmake/ResolveBuildInfo.cmake)")
  endif()
  set_property(GLOBAL PROPERTY GT3R_BUILD_INFO_PREFIXES ${A_APP_PREFIX} ${A_ENGINE_PREFIX})
  add_custom_target(gt3r_build_info_stamp
    COMMAND ${_resolve}
    BYPRODUCTS ${_src}
    COMMENT "Build information" VERBATIM)
  add_library(gt3r_build_info STATIC ${_src})
  add_dependencies(gt3r_build_info gt3r_build_info_stamp)
  target_include_directories(gt3r_build_info PRIVATE ${GT3R_BUILD_INFO_DIR}/../src)
  target_compile_definitions(gt3r_build_info PRIVATE "GT3R_BUILD_CONFIG=\"$<CONFIG>\"")
endfunction()

function(gt3r_check_build_info target)
  get_property(_prefixes GLOBAL PROPERTY GT3R_BUILD_INFO_PREFIXES)
  list(GET _prefixes 0 _app)
  add_custom_command(TARGET ${target} POST_BUILD
    COMMAND ${CMAKE_COMMAND} "-DPROGRAM=$<TARGET_FILE:${target}>" "-DINFO=${CMAKE_BINARY_DIR}/generated/build_info_data.cpp"
            -DAPP_NOTICE_SHA256=${${_app}_NOTICE_SHA256} -DENGINE_NOTICE_SHA256=${GT3R_NOTICE_SHA256}
            -P ${GT3R_BUILD_INFO_DIR}/CheckBuildInfo.cmake
    VERBATIM)
endfunction()
