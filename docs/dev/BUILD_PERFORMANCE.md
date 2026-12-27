# Measuring desktop builds

A high ccache hit percentage can hide most of the remaining compile time. In [PR 854 on Linux](https://github.com/matt-pulsipher/GT3-revisited/actions/runs/52066702265/job/160992078731) 733 of 735 cacheable calls hit, out of 1,098 calls. On [macOS](https://github.com/matt-pulsipher/GT3-revisited/actions/runs/52066702265/job/160992078746) 732 of 734 hit, out of 1,001. Both summaries showed 99.73%. Local `ccache -sv` attributed **363 of 363 Linux and 267 of 267 macOS uncacheable calls** to `Could not use precompiled header`.

Counting source files alone is misleading. On macOS the 267 include 225 SDL and 42 glslang calls, including two PCH creation commands. SDL's dynapi file skips PCH. The two resource-limit objects also compile normally. Another 24 SDL Objective-C files and one engine Objective-C++ file originally bypassed the C and C++ launchers entirely.

## Results

Elapsed seconds on one arm64 Mac, Apple Clang 21, CMake 4.3.3, Ninja 1.13.2 with ten jobs and ccache 4.14.4. Both variants use the sources of `7999c502` (PR 854) and the same patched SDL 3.4.22, glslang 16.6.0 and other pinned dependencies. The after rows include the PCH, Apple launcher, path and object changes. The parser follow-up is measured separately below. The implementation branch starts at the PR's parent so it does not include the unrelated relay test change.

| Case | Version | Configure | Objects | Link | CTest | Direct | Preprocessed | Miss | Uncacheable |
| --- | --- | ---: | ---: | ---: | ---: | ---: | ---: | ---: | ---: |
| Cold | Before | 53.28 | 313.61 | 2.72 | 25.64 | 0 | 21 | 713 | 267 |
| Cold | After | 35.96 | 175.91 | 2.01 | 21.47 | 0 | 0 | 1003 | 0 |
| Fresh, warm | Before | 39.12 | 17.11 | 1.89 | 20.76 | 733 | 0 | 1 | 267 |
| Fresh, warm | After | 30.30 | 4.65 | 1.68 | 18.09 | 1000 | 2 | 1 | 0 |
| Other worktree | Before | 39.23 | 23.55 | 1.94 | 18.52 | 532 | 196 | 6 | 267 |
| Other worktree | After | 29.21 | 8.10 | 1.68 | 17.84 | 995 | 2 | 6 | 0 |
| Source edit | Before | — | 2.30 | 2.06 | 18.65 | 0 | 0 | 3 | 0 |
| Source edit | After | — | 1.26 | 1.64 | 17.92 | 0 | 0 | 2 | 0 |
| Header edit | Before | — | 31.46 | 2.08 | 20.59 | 0 | 18 | 90 | 0 |
| Header edit | After | — | 31.71 | 1.79 | 19.45 | 0 | 0 | 88 | 0 |

The right four columns count ccache calls. No configuration ran for either edit. Both the unit and build-info tests passed in every row without a disc. The generated build identity still changes with the source. Running the tests again with the parser fix preserved all 1,776 registered cases, including the shader examples.

These are single observations on a shared machine. Some Linux and macOS runs overlapped and the host's throughput changed substantially. The full cold and configure differences cannot be attributed to these edits. The header edit shows fewer calls but no clear elapsed gain. Use the focused measurements below to judge each change.

### Focused measurements

| Change | Before | After | What ran |
| --- | ---: | ---: | --- |
| Skip SDL and glslang PCH under ccache, cold | 14.24 s | 21.60 s | Same 290 dependency objects, empty caches |
| Same, warm | 13.64 s | 3.08 s | Rebuilt those objects, 267 uncacheable calls fell to zero |
| Apple launchers, warm | 2.56 s | 0.30 s | All 25 Apple files hit directly. First fill took 4.23 s |
| Limit the absolute path to five sources | 10.82 s | 5.24 s | 180 test objects in another worktree, 175 preprocessed hits became direct and the five readers still missed |
| Share UI objects after limiting the path | 6.26 s | 4.72 s | 42 versus 21 UI commands with an empty cache. The first run also refreshed one build-info object |
| Reuse an unchanged configured directory | 29.21 s | 0.66 s | Fresh versus repeated CMake in the second worktree. A no-op build took 0.24 s |

The Linux reproduction used Ubuntu 24.04 arm64, ccache 4.9.1 and six jobs, building only `SDL3-static glslang`. Cleaning and rebuilding those targets with PCH took 64.66 s cold and 62.96 s warm. Without PCH the first build took 83.44 s (one existing dynapi hit) and a warm build took 22.73 s. The two remaining errors were `bad_input_file` in `Scan.cpp` and `glslang_tab.cpp`. The ccache log showed a failed lookup of `MachineIndependent/glslang.y`, a relative name in the generated parser's line directives.

With just those two objects, staging the three referenced files via `configure_file(COPYONLY)` changed the warm run from 13.60 s (two fallbacks) to 0.035 s (two direct hits). First runs took 9.83 and 9.59 s. The next macOS parser rebuild also had two direct hits. The originals and actual include paths stay untouched. CMake tracks the copies. No sloppiness flags, ignored headers, frozen probe results or changes to cache restore policy are needed.

A final Linux run of the two dependency targets with both fixes and an empty cache took 43.24 s cold. After a target clean it took **0.67 s warm, 362 direct hits out of 362 calls**, zero fallbacks. This last run had no competing benchmark. The cold times above were collected under different loads. The two missing calls relative to the original 364 are PCH creation.

The implementation branch also passed both CTest entries on its original test sources in 158.46 s, including the relay wait. The relay server's five network files also occur in the engine, but the relay builds independently with different include paths and definitions. The measured desktop checks exclude it. Keeping that target independent avoids pulling game dependencies into a server build.

### What to keep

- Prefer an existing build directory when the toolchain and target platform are unchanged. On fresh builds SDL probes platform and libc capabilities. The default configuration already excludes dependency examples, test libraries, tools and unused shader backends. Using this machine's system SDL 3.4.18 would change the version and omit project patches. Disabling shader mods would remove functionality and skip tests. Neither shortcut is used. For relay-only work the existing standalone `tools/gt3r-relay` project already skips game dependencies.
- The fetched SDL target follows the C launcher and glslang follows C++. Uncached release builds retain both PCHs. With tests off and a macOS 12 deployment target, the generated game and tool build commands and install scripts matched byte for byte. Also checked generation with shared SDL, individual launchers, tools off and shader mods off. This does not validate signing or other platform packages.
- GT4 uses its own top-level target definitions and pins GT3's dependency script. Apply these changes in its top-level build without changing that pin. Tourist Trophy at `61ad16a` configures through GT4 and supplies a separate GT3 checkout. It can use the cache changes after adopting the corresponding build logic. It turns off GT4 tools and tests and replaces several UI sources. Keep its overlay objects separate. The GT3 and GT4 fixture-path and test-sharing gains do not apply to that configuration.

### Repeating the measurements

Use two disposable worktrees of the same revision, the same relative `build` directory and a private cache per variant. Start cold with an empty cache, then recreate the build directory at the same path, then build in the second worktree with the first tree's cache. Reset statistics before each build. Never clear a shared cache for this experiment. For the two incremental runs, keep the first tree's warm build. Append `static_assert(sizeof(char) == 1);` first to `src/app/ui.cpp`, then to `src/app/ui.h` with the first edit still in place. This changes preprocessor input without changing behavior. Restore both files afterwards.

For each fresh configuration, use Ninja Release, `-DGT3R_FETCH_SDL=ON` and both `-DCMAKE_C_COMPILER_LAUNCHER=ccache` and `-DCMAKE_CXX_COMPILER_LAUNCHER=ccache`. For the updated Apple check export `CMAKE_OBJC_COMPILER_LAUNCHER=ccache` and `CMAKE_OBJCXX_COMPILER_LAUNCHER=ccache` before configuring. Point `CCACHE_BASEDIR` at the current worktree, set `CCACHE_COMPILERCHECK=content` and `CCACHE_MAXSIZE=1G`. Keep directory hashing enabled and sloppiness empty. For offline timings point `FETCHCONTENT_SOURCE_DIR_<NAME>` at identical, already prepared dependency sources, including the platform's SDL patches. The overrides skip FetchContent patching. Keep downloads out of configure timings.

Time CMake configuration separately. Run the equivalent of the following from the build directory in Bash. The first Ninja invocation builds the object prerequisites, including code generation and required static archives. The second links the executables and runs post-build checks. Verify the second log has no compilation. The two invocations each run the normal build-info check. Do not sum parallel Ninja edge times as elapsed time.

```bash
set -e
targets=(gt3r gt3tool gt3r_tests)
ccache -z
objects=()
while IFS= read -r object; do objects+=("$object"); done < <(ninja -t inputs "${targets[@]}" | grep '[.]o$')
time ninja -j10 "${objects[@]}"
time ninja -j10 "${targets[@]}"
ccache -sv
time ctest -C Release --output-on-failure
```
