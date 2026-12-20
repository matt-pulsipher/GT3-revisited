# Checks that a built program holds its build information, with the projects' copyright lines and
# repositories (gt3r_check_build_info, BuildInfo.cmake):
#   cmake -DPROGRAM=<file> -DINFO=<build_info_data.cpp> -DAPP_NOTICE_SHA256=<digest> -DENGINE_NOTICE_SHA256=<digest>
#         -P CheckBuildInfo.cmake

file(STRINGS "${INFO}" _line REGEX "\"build-info[|]" LIMIT_COUNT 1 ENCODING UTF-8)
if(NOT _line MATCHES "([|]app=.*[|])\",$")
  message(FATAL_ERROR "${INFO} has no build information (cmake/ResolveBuildInfo.cmake)")
endif()
set(_want "${CMAKE_MATCH_1}") # (plain characters: no escapes)
file(STRINGS "${PROGRAM}" _lines REGEX "[|]app=[^|]*[|]app-revision=")
string(FIND "${_lines}" "${_want}" _at)
if(_at EQUAL -1)
  message(FATAL_ERROR "${PROGRAM} does not hold its build information (src/base/build_info.h)")
endif()
foreach(_tree app engine)
  string(TOUPPER ${_tree} _t)
  set(_digest "")
  if("${_lines}" MATCHES "[|]${_tree}-notice=([^|]*)[|]${_tree}-upstream=([^|]*)[|]")
    string(SHA256 _digest "${CMAKE_MATCH_1}\n${CMAKE_MATCH_2}")
  endif()
  if(NOT _digest STREQUAL "${${_t}_NOTICE_SHA256}")
    message(FATAL_ERROR "${PROGRAM} does not hold the ${_tree}'s copyright line and repository (cmake/BuildInfo.cmake)")
  endif()
endforeach()
