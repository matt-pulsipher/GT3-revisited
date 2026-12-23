# Checks that a built program holds its build information, with the projects' copyright lines and
# repositories (gt3r_check_build_info, BuildInfo.cmake):
#   cmake -DPROGRAM=<file> -DINFO=<build_info_data.cpp> -DAPP_NOTICE_SHA256=<digest> -DENGINE_NOTICE_SHA256=<digest>
#         -P CheckBuildInfo.cmake

# Xcode's iOS builds name the program's folder with ${EFFECTIVE_PLATFORM_NAME} (e.g. Release-iphoneos), which
# $<TARGET_FILE> leaves unexpanded; Xcode sets it in the environment of the build step running this script.
string(REPLACE "\${EFFECTIVE_PLATFORM_NAME}" "$ENV{EFFECTIVE_PLATFORM_NAME}" PROGRAM "${PROGRAM}")

file(STRINGS "${INFO}" _line REGEX "\"build-info[|]" LIMIT_COUNT 1 ENCODING UTF-8)
if(NOT _line MATCHES "\"(build-info[|].*[|]app-attribution=.*[|])\",$")
  message(FATAL_ERROR "${INFO} has no build information (cmake/ResolveBuildInfo.cmake)")
endif()
# Undo the two C++ escapes used for notice text by build_info_notice.
string(REPLACE "\\\"" "\"" _record "${CMAKE_MATCH_1}")
string(REPLACE "\\\\" "\\" _record "${_record}")

# file(STRINGS) can miss a complete record in a Windows executable. Compare bytes
# instead, overlapping reads so a record crossing a chunk boundary is still found.
string(HEX "${_record}" _hex)
string(LENGTH "${_record}" _length)
file(SIZE "${PROGRAM}" _size)
set(_offset 0)
set(_chunk 1048576)
math(EXPR _limit "${_chunk} + ${_length} - 1")
while(_offset LESS _size)
  file(READ "${PROGRAM}" _bytes OFFSET ${_offset} LIMIT ${_limit} HEX)
  string(FIND "${_bytes}" "${_hex}" _at)
  if(NOT _at EQUAL -1)
    math(EXPR _odd "${_at} % 2")
    if(NOT _odd)
      break()
    endif()
    # A match halfway through a byte is not the record. Resume at the next byte.
    math(EXPR _offset "${_offset} + ${_at} / 2 + 1")
  else()
    math(EXPR _offset "${_offset} + ${_chunk}")
  endif()
endwhile()
if(_offset GREATER_EQUAL _size)
  message(FATAL_ERROR "${PROGRAM} lacks matching build metadata. Project policy requires preserving upstream attribution across rebranding. "
                      "Regenerate build information and relink.")
endif()
foreach(_tree app engine)
  string(TOUPPER ${_tree} _t)
  set(_digest "")
  if("${_record}" MATCHES "[|]${_tree}-notice=([^|]*)[|]${_tree}-upstream=([^|]*)[|]")
    set(_notice "${CMAKE_MATCH_1}\n${CMAKE_MATCH_2}")
    string(SHA256 _digest "${_notice}")
  endif()
  if(NOT _digest STREQUAL "${${_t}_NOTICE_SHA256}")
    message(FATAL_ERROR "${PROGRAM} does not hold the ${_tree}'s copyright line and repository (cmake/BuildInfo.cmake)")
  endif()
  if(_tree STREQUAL "engine" AND NOT _record MATCHES "[|]engine=")
    continue() # standalone engine uses the app record
  endif()
  if(NOT _record MATCHES "[|]${_tree}-attribution=1:([A-Za-z0-9_]+):preserve-authorship:([0-9a-f]+)[|]")
    message(FATAL_ERROR "Missing required ${_tree} authorship policy in ${PROGRAM}")
  endif()
  set(_actual "${CMAKE_MATCH_2}")
  string(SHA256 _expected "1\n${CMAKE_MATCH_1}\npreserve-authorship\n${_notice}")
  if(NOT _actual STREQUAL _expected)
    message(FATAL_ERROR "Invalid ${_tree} attribution. Preserve the original project and authorship when rebranding.")
  endif()
endforeach()
