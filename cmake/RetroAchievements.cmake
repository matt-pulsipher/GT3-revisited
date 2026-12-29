# The runtime, HTTP API and disc hashing library. The game always supplies the
# PS2 sectors, including for CHDs and Android document URIs.
include(FetchContent)
if(POLICY CMP0135)
  cmake_policy(SET CMP0135 NEW)
endif()
FetchContent_Declare(rcheevos
  URL https://codeload.github.com/RetroAchievements/rcheevos/tar.gz/1433173220a7eaede6a9ed7a18e94117be1821e0 # 12.5.0
  URL_HASH SHA256=da635153d2dab228f3a3ef672bae56a7a6e5f57f1aacd420133521c5d3768cec
  PATCH_COMMAND "${CMAKE_COMMAND}" -P "${CMAKE_CURRENT_LIST_DIR}/patches/rcheevos-offset.cmake")
FetchContent_MakeAvailable(rcheevos)
file(GLOB _rc_sources "${rcheevos_SOURCE_DIR}/src/rcheevos/*.c" "${rcheevos_SOURCE_DIR}/src/rapi/*.c")
set(_rc_base rc_client rc_compat rc_util rc_version rhash/cdreader rhash/hash rhash/hash_disc rhash/hash_rom rhash/md5)
list(TRANSFORM _rc_base PREPEND "${rcheevos_SOURCE_DIR}/src/")
list(TRANSFORM _rc_base APPEND ".c")
add_library(gt3r_rcheevos STATIC ${_rc_sources} ${_rc_base})
set_target_properties(gt3r_rcheevos PROPERTIES POSITION_INDEPENDENT_CODE ON)
target_include_directories(gt3r_rcheevos SYSTEM PUBLIC "${rcheevos_SOURCE_DIR}/include")
target_compile_definitions(gt3r_rcheevos PUBLIC RC_HASH_NO_ENCRYPTED RC_HASH_NO_ZIP RC_CLIENT_SUPPORTS_HASH)

function(gt3r_add_achievements target)
  target_link_libraries(${target} PRIVATE gt3r_rcheevos)
  if(APPLE)
    set(_http "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/../src/achievements/http_apple.mm")
    target_sources(${target} PRIVATE "${_http}")
    set_source_files_properties("${_http}" PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
  elseif(WIN32)
    target_link_libraries(${target} PRIVATE winhttp)
  elseif(NOT ANDROID)
    find_package(CURL REQUIRED)
    target_link_libraries(${target} PRIVATE CURL::libcurl)
  endif()
endfunction()
