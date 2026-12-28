# cmake/ResolveBuildInfo.cmake on repositories made here (ctest: build_info). No network, no game data.
#   cmake -DGIT=<git> -DWORK=<scratch folder> -P test_build_info.cmake

cmake_minimum_required(VERSION 3.21)

set(SCRIPT ${CMAKE_CURRENT_LIST_DIR}/../../cmake/ResolveBuildInfo.cmake)
include(${SCRIPT}) # (without OUT: its functions)
set(failures 0)

macro(check what got want)
  if(NOT "${got}" STREQUAL "${want}")
    message("FAILED ${what}\n  got:  ${got}\n  want: ${want}")
    math(EXPR failures "${failures} + 1")
  endif()
endmacro()

# This run's own CI and packager variables, and the machine's git settings, stay out of the tests.
foreach(v GITHUB_ACTIONS GITHUB_SHA GITHUB_REF GITHUB_REPOSITORY GITHUB_SERVER_URL GITHUB_EVENT_PATH SOURCE_DATE_EPOCH
        APP_SOURCE_REPOSITORY APP_SOURCE_REVISION APP_SOURCE_BRANCH APP_SOURCE_TAG
        ENG_SOURCE_REPOSITORY ENG_SOURCE_REVISION ENG_SOURCE_BRANCH ENG_SOURCE_TAG)
  unset(ENV{${v}})
endforeach()
file(REMOVE_RECURSE "${WORK}")
file(MAKE_DIRECTORY "${WORK}")
file(WRITE "${WORK}/gitconfig" "[user]\n\tname = Test\n\temail = test@example.com\n[init]\n\tdefaultBranch = main\n[protocol \"file\"]\n\tallow = always\n[core]\n\tautocrlf = false\n")
set(ENV{GIT_CONFIG_GLOBAL} "${WORK}/gitconfig")
set(ENV{GIT_CONFIG_NOSYSTEM} 1)

# --- addresses -------------------------------------------------------------------

function(check_url url want)
  build_info_repository(got "${url}")
  check("address ${url}" "${got}" "${want}")
  set(failures ${failures} PARENT_SCOPE)
endfunction()

foreach(url
    https://github.com/example/project.git
    git@github.com:example/project.git
    ssh://git@github.com/example/project.git
    https://github.com/example/project
    https://github.com/example/project/
    HTTPS://GitHub.com/example/project.git
    https://www.github.com/example/project
    git://github.com/example/project.git
    git+ssh://git@github.com/example/project.git
    ssh://git@ssh.github.com:443/example/project.git
    https://someone@github.com/example/project.git
    https://someone:s3cret@github.com/example/project.git
    https://x-access-token:ghs_abc@def@github.com/example/project.git
    "https://github.com/example/project.git?token=s3cret"
    "https://github.com/example/project#readme")
  check_url("${url}" "github.com/example/project")
endforeach()
check_url("https://gitlab.com/group/sub.group/project.git" "gitlab.com/group/sub.group/project")
check_url("https://git.example.org:8443/me/project" "git.example.org/me/project")
check_url("git@git.sr.ht:~someone/project" "git.sr.ht/~someone/project")
foreach(url "" /home/someone/project ../project ./a/b "C:\\Users\\someone\\project" C:/Users/someone/project
    file:///home/someone/project "~/project" "\\\\server\\share\\project"
    ssh://someone@192.168.1.20/srv/project.git https://10.0.0.5/a/b "https://[fe80::1]/a/b" git@server:a/b
    git@github.com-work:example/project.git https://server.local/a/b https://git.corp/a/b https://box.tail1234.ts.net/a/b
    ssh://someone@box.example.com/home/someone/project.git someone@box.example.com:/srv/git/project.git
    ssh://box.example.com/~someone/project someone@box.example.com:project.git https://localhost/a/b
    https://github.com/example https://github.com/../project "https://github.com/a b/c" "https://github.com/a/\"b"
    "https://someone:pass/word@github.com/example/project" "https://some.one:pass#word@github.com/example/project"
    "javascript://github.com/a/b" "https://github.com/a/b;c")
  check_url("${url}" "")
endforeach()
string(REPEAT "a" 300 long)
check_url("https://github.com/example/${long}" "")

build_info_text(got "feature/\"x\"\\n\$(id);\ttab")
check("text: quotes, backslashes, control characters" "${got}" "feature/_x__n_(id)__tab")
build_info_text(got "${long}")
string(LENGTH "${got}" n)
check("text: length" "${n}" "160")

# --- source trees ----------------------------------------------------------------

function(git dir)
  execute_process(COMMAND "${GIT}" -C "${dir}" ${ARGN} RESULT_VARIABLE rc OUTPUT_VARIABLE out ERROR_VARIABLE err
                  OUTPUT_STRIP_TRAILING_WHITESPACE)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "git ${ARGN} in ${dir}: ${err}")
  endif()
  set(git_out "${out}" PARENT_SCOPE)
endfunction()

# The two projects' copyright lines and repositories, and their digests (BuildInfo.cmake).
set(app_line "Copyright (c) 2026 A \"B\" C")
set(eng_line "Copyright (c) 2026 D")
string(SHA256 app_digest "${app_line}\ngithub.com/example/app")
string(SHA256 eng_digest "${eng_line}\ngithub.com/example/engine")
set(notices -DAPP_UPSTREAM=github.com/example/app -DAPP_NOTICE_SHA256=${app_digest}
            -DENG_UPSTREAM=github.com/example/engine -DENG_NOTICE_SHA256=${eng_digest})

# Runs the script for `app` (and `engine`), as a build does: the file's text in `info`.
function(resolve app engine)
  set(args)
  if(engine)
    list(APPEND args "-DENGINE_DIR=${engine}" -DENGINE_PREFIX=ENG -DENGINE_PATH=engine/eng)
  endif()
  execute_process(COMMAND ${CMAKE_COMMAND} "-DOUT=${WORK}/info.cpp" "-DGIT=${GIT}" "-DAPP_DIR=${app}" -DAPP_PREFIX=APP
                          ${args} ${notices} ${ARGN} -P ${SCRIPT} RESULT_VARIABLE rc ERROR_VARIABLE err)
  if(NOT rc EQUAL 0)
    message(FATAL_ERROR "ResolveBuildInfo.cmake: ${err}")
  endif()
  file(READ "${WORK}/info.cpp" text)
  set(info "${text}" PARENT_SCOPE)
endfunction()

function(check_has what text)
  string(FIND "${info}" "${text}" at)
  if(at EQUAL -1)
    message("FAILED ${what}\n  missing: ${text}\n  in:\n${info}")
    math(EXPR failures "${failures} + 1")
    set(failures ${failures} PARENT_SCOPE)
  endif()
endfunction()

# The app's fields: source tree, branch, tag.
function(check_app what repository revision state branch tag)
  string(REGEX MATCH "\n        {\"Copyright [^\n]*\", \"github.com/example/app\", \"([^\"]*)\", \"([^\"]*)\", TreeState::([A-Za-z]+), \"[0-9a-f]*\"},\n        \"([^\"]*)\",\n        \"([^\"]*)\"," _ "${info}")
  check("${what}" "${CMAKE_MATCH_1}|${CMAKE_MATCH_2}|${CMAKE_MATCH_3}|${CMAKE_MATCH_4}|${CMAKE_MATCH_5}"
        "${repository}|${revision}|${state}|${branch}|${tag}")
  set(failures ${failures} PARENT_SCOPE)
endfunction()

function(digest out) # (the app's)
  string(REGEX MATCH "TreeState::[A-Za-z]+, \"([0-9a-f]*)\"" _ "${info}")
  set(${out} "${CMAKE_MATCH_1}" PARENT_SCOPE)
endfunction()

set(eng "${WORK}/eng")
file(WRITE "${eng}/engine.txt" "engine\n")
file(WRITE "${eng}/LICENSE" "MIT License\n\n${eng_line}\n")
git("${WORK}" init -q eng)
git("${eng}" add -A)
git("${eng}" commit -q -m one)
set(app "${WORK}/app")
file(WRITE "${app}/LICENSE" "MIT License\n\n${app_line}\n")
file(WRITE "${app}/a.txt" "one\n")
git("${WORK}" init -q app)
git("${app}" add -A)
git("${app}" submodule --quiet add "${eng}" engine/eng)
git("${app}" commit -q -m one)
git("${app}" remote add origin https://someone:s3cret@github.com/example/app.git)
git("${app}" rev-parse HEAD)
set(one "${git_out}")
set(sub "${app}/engine/eng")
git("${sub}" remote set-url origin git@github.com:example/engine.git)
git("${sub}" rev-parse HEAD)
set(eng_one "${git_out}")

resolve("${app}" "${sub}")
check_app("a clean checkout" github.com/example/app ${one} Clean main None)
check_has("the engine" "{\"${eng_line}\", \"github.com/example/engine\", \"github.com/example/engine\", \"${eng_one}\", TreeState::Clean, \"\"},\n        \"${eng_one}\",")
check_has("the copyright line" "{\"Copyright (c) 2026 A \\\"B\\\" C\", \"github.com/example/app\",")

check_has("the line in the program" "|app=github.com/example/app|app-revision=${one}|app-state=Clean|app-changes=|engine=github.com/example/engine|engine-revision=${eng_one}|engine-state=Clean|engine-changes=|branch=main|tag=None|\"")

# A program with the line, with another build's, without one, and with another notice (CheckBuildInfo.cmake).
string(REGEX MATCH "\"(build-info[^\n]*)\"," _ "${info}")
string(REPLACE "\\\"" "\"" line "${CMAKE_MATCH_1}") # (as compiled)
function(check_program what text want)
  file(WRITE "${WORK}/program" "${text}")
  execute_process(COMMAND ${CMAKE_COMMAND} "-DPROGRAM=${WORK}/program" "-DINFO=${WORK}/info.cpp"
                          -DAPP_NOTICE_SHA256=${app_digest} -DENGINE_NOTICE_SHA256=${eng_digest}
                          -P ${CMAKE_CURRENT_LIST_DIR}/../../cmake/CheckBuildInfo.cmake RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
  if(NOT rc EQUAL 0)
    set(rc 1)
  endif()
  check("${what}" "${rc}" "${want}")
  set(failures ${failures} PARENT_SCOPE)
endfunction()
check_program("a program with its line" "code ${line} code" 0)
# Binary data before the record need not be text. Split the record across the first read boundary.
string(ASCII 255 254 bom)
string(REPEAT "x" 1048570 padding)
check_program("a record across binary chunks" "${bom}${padding}${line}" 0)
string(REPLACE "app-upstream" "app-\rupstream" broken "${line}")
check_program("a stray byte in the record" "${broken}" 1)
check_program("ignore an unrelated diagnostic" "error |app-notice=X|app-upstream=Y|app=Z|app-revision=0\n${line}" 0)
check_program("a program without the line" "code code" 1)
string(REPLACE "${one}" "${eng_one}" other "${line}")
check_program("a program with another commit's line" "code ${other} code" 1)
foreach(text "app-attribution=1:APP" "engine-attribution=1:ENG" "preserve-authorship" "A \"B\" C" "2026 D" "app-upstream=github.com/example" "engine-upstream=github.com/example")
  string(REPLACE "${text}" "X" other "${line}")
  check_program("a program without ${text}" "code ${other} code" 1)
endforeach()

# Rebuild the generated records from source after deletion or modification.
file(REMOVE "${WORK}/info.cpp")
resolve("${app}" "${sub}")
check_has("recreated app attribution" "|app-attribution=1:APP:preserve-authorship:")
file(WRITE "${WORK}/info.cpp" "stale")
resolve("${app}" "${sub}")
check_has("restored engine attribution" "|engine-attribution=1:ENG:preserve-authorship:")

# The trees' notices: the project's line is needed, other ones go beside it.
function(check_notice what dir text want)
  file(READ "${dir}/LICENSE" before)
  file(WRITE "${dir}/LICENSE" "${text}")
  execute_process(COMMAND ${CMAKE_COMMAND} "-DOUT=${WORK}/notice.cpp" "-DGIT=${GIT}" "-DAPP_DIR=${app}" -DAPP_PREFIX=APP
                          "-DENGINE_DIR=${sub}" -DENGINE_PREFIX=ENG -DENGINE_PATH=engine/eng ${notices} ${ARGN} -P ${SCRIPT}
                  RESULT_VARIABLE rc OUTPUT_QUIET ERROR_QUIET)
  if(NOT rc EQUAL 0)
    set(rc 1)
  endif()
  check("${what}" "${rc}" "${want}")
  file(WRITE "${dir}/LICENSE" "${before}")
  set(failures ${failures} PARENT_SCOPE)
endfunction()
check_notice("another name in the app's LICENSE" "${app}" "Copyright (c) 2026 X\n" 1)
check_notice("no copyright line in the app's LICENSE" "${app}" "MIT License\n" 1)
check_notice("another name in the engine's LICENSE" "${sub}" "Copyright (c) 2026 X\n" 1)
check_notice("another repository" "${app}" "${app_line}\n" 1 -DAPP_UPSTREAM=github.com/x/app)
check_notice("Windows line ends" "${app}" "MIT License\r\n\r\n${app_line}\r\n" 0)
check_notice("a fork's line beside it" "${app}" "Copyright (c) 2027 X; Y\n${app_line}\n" 0)
file(READ "${WORK}/notice.cpp" text)
string(FIND "${text}" "\n        \"\\nCopyright (c) 2027 X; Y\",\n        {\"Copyright (c) 2026 A " at)
if(at EQUAL -1)
  message("FAILED the second copyright line in the file\n  not in notice.cpp:\n${text}")
  math(EXPR failures "${failures} + 1")
endif()

# Unchanged: the file isn't touched, whatever the time. SOURCE_DATE_EPOCH sets it.
file(READ "${WORK}/info.cpp" text)
string(REGEX REPLACE "\"[^\"\n]*\", // built" "\"2000-01-01 00:00:00 UTC\", // built" text "${text}")
file(WRITE "${WORK}/info.cpp" "${text}")
resolve("${app}" "${sub}")
check_has("an unchanged tree keeps the file" "2000-01-01 00:00:00 UTC")
set(ENV{SOURCE_DATE_EPOCH} 1766187720)
resolve("${app}" "${sub}")
check_has("SOURCE_DATE_EPOCH" "\"2025-12-19 23:42:00 UTC\", // built")
set(first "${info}")
file(REMOVE "${WORK}/info.cpp")
resolve("${app}" "${sub}")
check("the same again with SOURCE_DATE_EPOCH" "${info}" "${first}")
set(ENV{SOURCE_DATE_EPOCH} nonsense)
resolve("${app}" "${sub}")
check_app("a SOURCE_DATE_EPOCH that isn't a time" github.com/example/app ${one} Clean main None)
unset(ENV{SOURCE_DATE_EPOCH})

# Changes: unstaged, staged, the engine's, each tree on its own.
file(WRITE "${app}/untracked.txt" "x\n")
resolve("${app}" "${sub}")
check_app("an untracked file" github.com/example/app ${one} Clean main None)
file(WRITE "${app}/a.txt" "two\n")
resolve("${app}" "${sub}")
check_app("an unstaged change" github.com/example/app ${one} Modified main None)
check_has("the engine stays clean" "\"${eng_one}\", TreeState::Clean")
digest(d1)
git("${app}" add a.txt)
resolve("${app}" "${sub}")
check_app("a staged change" github.com/example/app ${one} Modified main None)
digest(d2)
check("the same change has the same digest" "${d2}" "${d1}")
file(WRITE "${app}/a.txt" "three\n")
git("${app}" config diff.noprefix true)
resolve("${app}" "${sub}")
digest(d3)
if(d1 STREQUAL "" OR d1 STREQUAL d3)
  check("another change has another digest" "${d3}" "not ${d1}")
endif()
git("${app}" reset -q --hard)
file(WRITE "${sub}/engine.txt" "changed\n")
resolve("${app}" "${sub}")
check_app("only the engine changed" github.com/example/app ${one} Clean main None)
check_has("the engine's change" "\"${eng_one}\", TreeState::Modified")

# An engine commit other than the recorded one, then recorded.
git("${sub}" commit -q -am two)
git("${sub}" rev-parse HEAD)
set(eng_two "${git_out}")
resolve("${app}" "${sub}")
check_app("another engine commit leaves the app clean" github.com/example/app ${one} Clean main None)
check_has("the recorded engine commit" "\"${eng_two}\", TreeState::Clean, \"\"},\n        \"${eng_one}\",")
git("${app}" add engine/eng)
git("${app}" commit -q -m two)
git("${app}" rev-parse HEAD)
set(two "${git_out}")
resolve("${app}" "${sub}")
check_app("a new commit" github.com/example/app ${two} Clean main None)
check_has("the engine recorded" "\"${eng_two}\", TreeState::Clean, \"\"},\n        \"${eng_two}\",")

# Branches, tags, a detached HEAD, a worktree, a shallow clone.
git("${app}" checkout -q -b feature/x)
git("${app}" tag nightly)
git("${app}" tag v1.2.9)
git("${app}" tag -a v1.2.10 -m v1.2.10)
resolve("${app}" "")
check_app("a branch and its tags" github.com/example/app ${two} Clean feature/x v1.2.10)
check_has("no engine of its own" "        false,\n        {},\n")
git("${app}" worktree add -q --detach "${WORK}/tree" ${one})
resolve("${WORK}/tree" "")
check_app("a detached worktree" github.com/example/app ${one} Clean "" None)
git("${WORK}" clone -q --depth 1 --branch main "file://${app}" shallow)
resolve("${WORK}/shallow" "")
check_app("a shallow clone of a local path" "" ${two} Clean main v1.2.10)

# GitHub Actions: only for the commit it runs on.
set(ENV{GITHUB_ACTIONS} true)
set(ENV{GITHUB_SERVER_URL} https://github.com)
set(ENV{GITHUB_REPOSITORY} fork/app)
set(ENV{GITHUB_SHA} ${one})
set(ENV{GITHUB_REF} refs/pull/7/merge)
set(ENV{GITHUB_EVENT_PATH} "${WORK}/event.json")
file(WRITE "${WORK}/event.json" "{\"pull_request\":{\"body\":\"a; [b\",\"head\":{\"ref\":\"fix\",\"sha\":\"${two}\",\"repo\":{\"full_name\":\"other/app\"}}}}")
string(SUBSTRING "${two}" 0 12 two12)
resolve("${WORK}/tree" "${sub}")
check_app("a pull request's merge commit" github.com/fork/app ${one} Clean "pull/7/merge (other/app fix at ${two12})" None)
check_has("the engine isn't the run's repository" "\"github.com/example/engine\", \"github.com/example/engine\", ")
resolve("${app}" "")
check_app("a commit other than the run's" github.com/example/app ${two} Clean feature/x v1.2.10)
set(ENV{GITHUB_SHA} ${two})
git("${WORK}/tree" checkout -q ${two})
set(ENV{GITHUB_REF} refs/tags/nightly)
file(WRITE "${WORK}/event.json" "{\"base_ref\":\"refs/heads/main\"}")
resolve("${WORK}/tree" "")
check_app("a tag's run" github.com/fork/app ${two} Clean main nightly)
set(ENV{GITHUB_REF} refs/heads/main)
unset(ENV{GITHUB_EVENT_PATH})
resolve("${WORK}/tree" "")
check_app("a branch's run, detached" github.com/fork/app ${two} Clean main v1.2.10)
foreach(v GITHUB_ACTIONS GITHUB_SERVER_URL GITHUB_REPOSITORY GITHUB_SHA GITHUB_REF)
  unset(ENV{${v}})
endforeach()

# A source archive, also one unpacked inside another checkout; then with the packager's data.
file(WRITE "${app}/unpacked/a.txt" "x\n")
file(WRITE "${app}/unpacked/LICENSE" "${app_line}\n")
resolve("${app}/unpacked" "")
check_app("an archive" "" "" Unknown "" "")
resolve("${app}/unpacked" "" -DAPP_SOURCE_REPOSITORY=github.com/packager/app -DAPP_SOURCE_REVISION=${one} -DAPP_SOURCE_TAG=v1.0)
check_app("a packager's archive" github.com/packager/app ${one} Unknown "" v1.0)
set(ENV{APP_SOURCE_REPOSITORY} https://me:pw@github.com/packager/app.git)
set(ENV{APP_SOURCE_REVISION} ${one}-dirty)
set(ENV{APP_SOURCE_BRANCH} "a\"; b")
resolve("${app}/unpacked" "")
check_app("the same from the environment" github.com/packager/app ${one} Modified "a__ b" "")
resolve("${app}" "")
check_app("a checkout's own commit counts" github.com/packager/app ${two} Clean feature/x v1.2.10)
set(ENV{APP_SOURCE_REVISION} "not a commit")
resolve("${app}/unpacked" "")
check_app("a revision that isn't one" github.com/packager/app "" Unknown "a__ b" "")
foreach(v REPOSITORY REVISION BRANCH)
  unset(ENV{APP_SOURCE_${v}})
endforeach()

set(real_git "${GIT}")
set(GIT "")
resolve("${app}" "")
check_app("no git" "" "" Unknown "" "")
set(GIT "${real_git}")
git("${app}" remote remove origin)
resolve("${app}" "")
check_app("no origin" "" ${two} Clean feature/x v1.2.10)

file(REMOVE_RECURSE "${WORK}")
if(failures)
  message(FATAL_ERROR "${failures} failed")
endif()
message(STATUS "build_info: all passed")
