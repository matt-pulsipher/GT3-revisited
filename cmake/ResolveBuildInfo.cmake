# Writes the build information a game shows in its log (src/base/build_info.h) as a C++ source file:
#
#   cmake -DOUT=<file.cpp> -DGIT=<git, or empty> -DAPP_DIR=<source tree> -DAPP_PREFIX=GT3R
#         [-DENGINE_DIR=<engine tree> -DENGINE_PREFIX=GT3R -DENGINE_PATH=<its submodule path>]
#         -D<PREFIX>_UPSTREAM=<host/owner/repository> -D<PREFIX>_NOTICE_SHA256=<digest> (each tree's; BuildInfo.cmake)
#         -P ResolveBuildInfo.cmake
#
# cmake/BuildInfo.cmake runs it on every build. The file is rewritten only when something in it
# other than the build time changed, so an unchanged tree compiles and links nothing.
#
# <PREFIX>_SOURCE_REPOSITORY, _REVISION, _BRANCH and _TAG (a -D here, or the environment) describe a
# tree without git, such as a source archive. In a git checkout the checkout itself says its
# revision, and they only fill in what it can't: docs/dev/PLATFORMS.md "Build information".
#
# Included without OUT it only defines its functions (tests/cmake/test_build_info.cmake).

cmake_minimum_required(VERSION 3.21)

# Text from outside (branch and tag names, the environment) as plain characters that need no
# escaping in C++: anything else becomes "_", and long text is cut.
function(build_info_text out text)
  string(STRIP "${text}" _t)
  string(SUBSTRING "${_t}" 0 160 _t)
  string(REGEX REPLACE "[^A-Za-z0-9._/+@#():~ -]" "_" _t "${_t}")
  set(${out} "${_t}" PARENT_SCOPE)
endfunction()

# A repository's address as host/owner/repository, without credentials, port, query or ".git".
# "" for what isn't a public address: a local path, an IP address, a host without a public name
# (an ssh alias, *.local), a path in a server's file system.
function(build_info_repository out url)
  set(${out} "" PARENT_SCOPE)
  string(STRIP "${url}" _u)
  string(REGEX REPLACE "[?#].*$" "" _u "${_u}")
  set(_ssh FALSE)
  if(_u MATCHES "^([A-Za-z][A-Za-z0-9+.-]*)://([^/]+)/(.+)$")
    string(TOLOWER "${CMAKE_MATCH_1}" _scheme)
    set(_host "${CMAKE_MATCH_2}")
    set(_path "${CMAKE_MATCH_3}")
    if(NOT _scheme MATCHES "^(https?|git|ssh|git\\+ssh|ssh\\+git)$")
      return()
    endif()
    if(_scheme MATCHES "ssh")
      set(_ssh TRUE)
    endif()
  elseif(_u MATCHES "^([^/:]*@)?([^/:@]+):([^/].*)$") # git@host:owner/repository
    set(_host "${CMAKE_MATCH_2}")
    set(_path "${CMAKE_MATCH_3}")
    set(_ssh TRUE)
  else()
    return()
  endif()

  string(REGEX REPLACE "^.*@" "" _host "${_host}")
  string(REGEX REPLACE ":[0-9]*$" "" _host "${_host}")
  string(TOLOWER "${_host}" _host)
  if(_host MATCHES "^(ssh|www)\\.github\\.com$")
    set(_host github.com)
  elseif(_host STREQUAL "altssh.gitlab.com")
    set(_host gitlab.com)
  endif()
  if(NOT _host MATCHES "^[a-z0-9-]+(\\.[a-z0-9-]+)*\\.([a-z][a-z]+|xn--[a-z0-9-]+)$" OR
     _host MATCHES "\\.(local|localdomain|localhost|lan|home|internal|intranet|private|corp|arpa|ts\\.net)$")
    return()
  endif()

  string(REGEX REPLACE "/+$" "" _path "${_path}")
  string(REGEX REPLACE "\\.git$" "" _path "${_path}")
  if(NOT _path MATCHES "^~?[A-Za-z0-9_.-]+(/[A-Za-z0-9_.-]+)+$" OR _path MATCHES "(^|/)\\.\\.?(/|$)")
    return()
  endif()
  if(_path MATCHES "^~" AND NOT _host MATCHES "(^|\\.)sr\\.ht$") # (a home folder; SourceHut's owners are ~name)
    return()
  endif()
  if(_ssh AND NOT _host MATCHES "^(github\\.com|gitlab\\.com|bitbucket\\.org|codeberg\\.org)$" AND
     _path MATCHES "^(home|Users|root|srv|var|opt|mnt|media|data|tmp|usr|volume[0-9]*|Volumes)/")
    return()
  endif()
  string(LENGTH "${_host}/${_path}" _n)
  if(_n GREATER 200)
    return()
  endif()
  set(${out} "${_host}/${_path}" PARENT_SCOPE)
endfunction()

# git in `dir`: its output in ${out}, "" and ${out}_OK FALSE when it fails.
function(build_info_git out dir)
  set(_text "")
  set(_rc 1)
  if(GIT)
    execute_process(COMMAND "${GIT}" --no-optional-locks -C "${dir}" ${ARGN}
                    OUTPUT_VARIABLE _text RESULT_VARIABLE _rc ERROR_QUIET OUTPUT_STRIP_TRAILING_WHITESPACE)
  endif()
  if(_rc EQUAL 0)
    set(${out} "${_text}" PARENT_SCOPE)
    set(${out}_OK TRUE PARENT_SCOPE)
  else()
    set(${out} "" PARENT_SCOPE)
    set(${out}_OK FALSE PARENT_SCOPE)
  endif()
endfunction()

# What the packager says: a -D, or the environment.
function(build_info_given out name)
  if(DEFINED ${name} AND NOT "${${name}}" STREQUAL "")
    set(${out} "${${name}}" PARENT_SCOPE)
  else()
    set(${out} "$ENV{${name}}" PARENT_SCOPE)
  endif()
endfunction()

# A field of GitHub's event file ("" when there is none).
function(build_info_event out)
  set(_v "")
  if(NOT "$ENV{GITHUB_EVENT_PATH}" STREQUAL "" AND EXISTS "$ENV{GITHUB_EVENT_PATH}")
    file(READ "$ENV{GITHUB_EVENT_PATH}" _json)
    string(JSON _v ERROR_VARIABLE _err GET "${_json}" ${ARGN})
    if(_err)
      set(_v "")
    endif()
  endif()
  set(${out} "${_v}" PARENT_SCOPE)
endfunction()

# One source tree, into ${p}_REPOSITORY, _REVISION, _STATE (Clean, Modified, Unknown), _CHANGES,
# _BRANCH and _TAG. "" is unknown; _TAG is "None" when the commit has no tag.
function(build_info_tree p dir prefix)
  set(_repository "")
  set(_state Unknown)
  set(_changes "")
  set(_branch "")
  set(_tag "")

  # The tree's own repository, not one around it (an archive unpacked inside another checkout).
  build_info_git(_inside "${dir}" rev-parse --show-prefix)
  build_info_git(_revision "${dir}" rev-parse --verify HEAD)
  if(NOT _inside_OK OR NOT _inside STREQUAL "" OR NOT _revision MATCHES "^[0-9a-f]+$")
    set(_revision "")
  endif()

  if(NOT _revision STREQUAL "")
    # On GitHub Actions, only when the run's commit is the one checked out here.
    set(_ci FALSE)
    if("$ENV{GITHUB_ACTIONS}" STREQUAL "true" AND _revision STREQUAL "$ENV{GITHUB_SHA}")
      set(_ci TRUE)
    endif()

    build_info_git(_status "${dir}" status --porcelain --untracked-files=no --ignore-submodules=all)
    if(_status_OK)
      set(_state Clean)
      if(NOT _status STREQUAL "")
        set(_state Modified)
        # The changes' digest: the same changes to the same commit give the same one anywhere.
        execute_process(
          COMMAND "${GIT}" --no-optional-locks -C "${dir}" -c diff.suppressBlankEmpty=false diff HEAD --binary
                  --full-index --no-ext-diff --no-textconv --no-renames --no-color --diff-algorithm=myers
                  --no-indent-heuristic --unified=3 --inter-hunk-context=0 --src-prefix=a/ --dst-prefix=b/
                  --ignore-submodules=all
          OUTPUT_FILE "${OUT}.${prefix}.diff" RESULT_VARIABLE _rc ERROR_QUIET)
        if(EXISTS "${OUT}.${prefix}.diff")
          file(SIZE "${OUT}.${prefix}.diff" _size)
          if(_rc EQUAL 0 AND _size GREATER 0)
            file(SHA256 "${OUT}.${prefix}.diff" _changes)
            string(SUBSTRING "${_changes}" 0 16 _changes)
          endif()
          file(REMOVE "${OUT}.${prefix}.diff")
        endif()
      endif()
    endif()

    if(_ci)
      build_info_repository(_repository "$ENV{GITHUB_SERVER_URL}/$ENV{GITHUB_REPOSITORY}")
    endif()

    build_info_git(_branch "${dir}" symbolic-ref --quiet --short HEAD)
    if(_branch STREQUAL "" AND _ci)
      if("$ENV{GITHUB_REF}" MATCHES "^refs/heads/(.+)$")
        set(_branch "${CMAKE_MATCH_1}")
      elseif("$ENV{GITHUB_REF}" MATCHES "^refs/(pull/[0-9]+/.+)$")
        # A pull request builds its merge into the base branch: that commit is in the base
        # repository, and this names the commit it merges.
        set(_branch "${CMAKE_MATCH_1}")
        build_info_event(_head_ref pull_request head ref)
        build_info_event(_head_sha pull_request head sha)
        build_info_event(_head_repo pull_request head repo full_name)
        if(NOT _head_sha STREQUAL "")
          string(SUBSTRING "${_head_sha}" 0 12 _head_sha)
          string(SUBSTRING "${_head_ref}" 0 60 _head_ref)
          string(APPEND _branch " (${_head_repo} ${_head_ref} at ${_head_sha})")
        endif()
      elseif("$ENV{GITHUB_REF}" MATCHES "^refs/tags/")
        build_info_event(_base_ref base_ref) # (the branch whose newest commit was tagged, if one)
        if(_base_ref MATCHES "^refs/heads/(.+)$")
          set(_branch "${CMAKE_MATCH_1}")
        endif()
      endif()
    endif()

    # Of several tags: the run's own, then the newest version, then any.
    build_info_git(_tags "${dir}" tag --points-at HEAD --sort=-version:refname)
    if(_tags_OK)
      set(_tag None)
      if(_ci AND "$ENV{GITHUB_REF}" MATCHES "^refs/tags/(.+)$")
        set(_tag "${CMAKE_MATCH_1}")
      elseif("\n${_tags}" MATCHES "\n(v[0-9][^\n]*)")
        set(_tag "${CMAKE_MATCH_1}")
      elseif(_tags MATCHES "^([^\n]+)")
        set(_tag "${CMAKE_MATCH_1}")
      endif()
    endif()
  endif()

  if(_repository STREQUAL "")
    build_info_given(_given ${prefix}_SOURCE_REPOSITORY)
    if(_given MATCHES "^[^/:@]+/") # (host/owner/repository, as the log shows it)
      set(_given "https://${_given}")
    endif()
    build_info_repository(_repository "${_given}")
  endif()
  if(_repository STREQUAL "" AND NOT _revision STREQUAL "")
    build_info_git(_origin "${dir}" config --get remote.origin.url)
    build_info_repository(_repository "${_origin}")
    if(_repository STREQUAL "") # (an address shortened with url.<base>.insteadOf)
      build_info_git(_origin "${dir}" remote get-url origin)
      build_info_repository(_repository "${_origin}")
    endif()
  endif()
  if(_revision STREQUAL "")
    build_info_given(_given ${prefix}_SOURCE_REVISION)
    string(TOLOWER "${_given}" _given)
    if(_given MATCHES "^([0-9a-f]+)(-dirty)?$")
      set(_hex "${CMAKE_MATCH_1}")
      set(_mark "${CMAKE_MATCH_2}")
      string(LENGTH "${_hex}" _n)
      if(_n GREATER_EQUAL 7 AND _n LESS_EQUAL 64)
        set(_revision "${_hex}")
        if(NOT _mark STREQUAL "")
          set(_state Modified)
        endif()
      endif()
    endif()
    build_info_given(_tag ${prefix}_SOURCE_TAG)
  endif()
  if(_branch STREQUAL "")
    build_info_given(_branch ${prefix}_SOURCE_BRANCH)
  endif()

  build_info_text(_branch "${_branch}")
  build_info_text(_tag "${_tag}")
  foreach(_f REPOSITORY REVISION STATE CHANGES BRANCH TAG)
    string(TOLOWER "_${_f}" _v)
    set(${p}_${_f} "${${_v}}" PARENT_SCOPE)
  endforeach()
endfunction()

# The commit `dir`'s newest commit records for the submodule at `path` ("" when none).
function(build_info_recorded out dir path)
  set(${out} "" PARENT_SCOPE)
  build_info_git(_entry "${dir}" ls-tree HEAD -- "${path}")
  if(_entry MATCHES "^160000 commit ([0-9a-f]+)")
    set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
  endif()
endfunction()

# A tree's copyright line, into ${p}_NOTICE, and up to two more copyright lines its LICENSE has, into
# ${p}_ALSO. The line and the project's repository are the ones the digest was made of, or there is no build.
function(build_info_notice p dir prefix)
  set(_notice "")
  set(_also "")
  set(_lines "")
  if(EXISTS "${dir}/LICENSE")
    file(STRINGS "${dir}/LICENSE" _lines REGEX "^Copyright " ENCODING UTF-8)
  endif()
  string(ASCII 1 _first)
  string(ASCII 31 _last)
  set(_count 0)
  foreach(_line IN LISTS _lines)
    string(REGEX REPLACE "[${_first}-${_last}|]" " " _line "${_line}")
    string(STRIP "${_line}" _line)
    string(SHA256 _digest "${_line}\n${${prefix}_UPSTREAM}")
    if(_digest STREQUAL "${${prefix}_NOTICE_SHA256}")
      set(_notice "${_line}")
      string(SHA256 _identity "1\n${prefix}\npreserve-authorship\n${_line}\n${${prefix}_UPSTREAM}")
      set(${p}_ATTRIBUTION "{1, \"${prefix}\", true, \"${_identity}\"}" PARENT_SCOPE)
      set(${p}_POLICY "1:${prefix}:preserve-authorship:${_identity}" PARENT_SCOPE)
    elseif(_count LESS 2)
      math(EXPR _count "${_count} + 1")
      string(APPEND _also "\n${_line}")
    endif()
  endforeach()
  if(_notice STREQUAL "")
    message(FATAL_ERROR "Project policy preserves original authorship across rebranding. "
                        "${dir}/LICENSE needs the project's copyright line, and ${prefix}_UPSTREAM its repository "
                        "(cmake/BuildInfo.cmake). Other copyright lines go beside it.")
  endif()
  foreach(_f NOTICE ALSO)
    string(TOLOWER "_${_f}" _v)
    string(REPLACE "\\" "\\\\" _v "${${_v}}")
    string(REPLACE "\"" "\\\"" _v "${_v}")
    string(REPLACE "\n" "\\n" _v "${_v}")
    set(${p}_${_f} "${_v}" PARENT_SCOPE)
  endforeach()
endfunction()

if(NOT DEFINED OUT)
  return()
endif()

# A git hook's environment would point every git below at the hook's repository.
foreach(_v GIT_DIR GIT_WORK_TREE GIT_INDEX_FILE GIT_COMMON_DIR GIT_OBJECT_DIRECTORY GIT_NAMESPACE GIT_PREFIX)
  unset(ENV{${_v}})
endforeach()

build_info_notice(APP "${APP_DIR}" ${APP_PREFIX})
build_info_tree(APP "${APP_DIR}" ${APP_PREFIX})
set(APP_UPSTREAM "${${APP_PREFIX}_UPSTREAM}")
set(_engine "{}")
set(ENGINE_ATTRIBUTION "{}")
set(_recorded "")
set(_has_engine false)
if(ENGINE_DIR)
  set(_has_engine true)
  build_info_notice(ENGINE "${ENGINE_DIR}" ${ENGINE_PREFIX})
  build_info_tree(ENGINE "${ENGINE_DIR}" ${ENGINE_PREFIX})
  set(ENGINE_UPSTREAM "${${ENGINE_PREFIX}_UPSTREAM}")
  set(_engine "{\"${ENGINE_NOTICE}\", \"${ENGINE_UPSTREAM}\", \"${ENGINE_REPOSITORY}\", \"${ENGINE_REVISION}\", TreeState::${ENGINE_STATE}, \"${ENGINE_CHANGES}\"}")
  if(ENGINE_PATH AND NOT APP_REVISION STREQUAL "")
    build_info_recorded(_recorded "${APP_DIR}" "${ENGINE_PATH}")
  endif()
endif()

# SOURCE_DATE_EPOCH, when set, is the time string(TIMESTAMP) gives; one that isn't a number would stop it.
set(_fixed_time FALSE)
if("$ENV{SOURCE_DATE_EPOCH}" MATCHES "^[0-9]+$")
  set(_fixed_time TRUE)
else()
  unset(ENV{SOURCE_DATE_EPOCH})
endif()
string(TIMESTAMP _built "%Y-%m-%d %H:%M:%S UTC" UTC)

# The same in one line for the program file itself (BuildInfo::embedded), readable without running it.
# The engine's notice is there in every app: GT3 Revisited's own is the engine's.
set(_embedded "app-notice=${APP_NOTICE}|app-upstream=${APP_UPSTREAM}")
if(ENGINE_DIR)
  string(APPEND _embedded "|engine-notice=${ENGINE_NOTICE}|engine-upstream=${ENGINE_UPSTREAM}")
else()
  string(APPEND _embedded "|engine-notice=${APP_NOTICE}|engine-upstream=${APP_UPSTREAM}")
endif()
string(APPEND _embedded "|app-attribution=${APP_POLICY}")
if(ENGINE_DIR)
  string(APPEND _embedded "|engine-attribution=${ENGINE_POLICY}")
endif()
foreach(_p APP ENGINE)
  if(_p STREQUAL "APP" OR ENGINE_DIR)
    string(TOLOWER ${_p} _k)
    string(APPEND _embedded "|${_k}=${${_p}_REPOSITORY}|${_k}-revision=${${_p}_REVISION}|${_k}-state=${${_p}_STATE}|${_k}-changes=${${_p}_CHANGES}")
  endif()
endforeach()
string(APPEND _embedded "|branch=${APP_BRANCH}|tag=${APP_TAG}")

set(_text "// Generated by cmake/ResolveBuildInfo.cmake. Do not edit.
#include \"base/build_info.h\"
#include \"base/build_environment.h\"

namespace gt3r {

const BuildInfo& build_info() {
    static const BuildInfo info = {
        \"${APP_ALSO}\",
        {\"${APP_NOTICE}\", \"${APP_UPSTREAM}\", \"${APP_REPOSITORY}\", \"${APP_REVISION}\", TreeState::${APP_STATE}, \"${APP_CHANGES}\"},
        \"${APP_BRANCH}\",
        \"${APP_TAG}\",
        ${_has_engine},
        ${_engine},
        \"${_recorded}\",
        build_environment::configuration(),
        build_environment::platform(),
        build_environment::compiler(),
        \"${_built}\", // built
        \"build-info|${_embedded}|\",
        ${APP_ATTRIBUTION},
        ${ENGINE_ATTRIBUTION},
    };
    return info;
}

} // namespace gt3r
")
set(_old "")
if(EXISTS "${OUT}")
  file(READ "${OUT}" _old)
endif()
set(_new "${_text}")
if(NOT _fixed_time) # the time alone is no change
  string(REGEX REPLACE "\"[^\"\n]*\", // built" "" _old "${_old}")
  string(REGEX REPLACE "\"[^\"\n]*\", // built" "" _new "${_new}")
endif()
if(NOT _old STREQUAL _new)
  file(WRITE "${OUT}" "${_text}")
endif()
