#!/bin/sh
# Fetches the SDL3 source used for both the Java glue and the native build.
#   android/fetch-sdl.sh        SDL 3.4 for the phone/tablet APK (third_party/SDL)
#   android/fetch-sdl.sh --xr   SDL's development branch for the Meta Quest APK
#                               (third_party/SDL-xr; SDL_GPU's OpenXR support, docs/dev/VR.md)
set -e
cd "$(dirname "$0")"
TAG=release-3.4.22
# Keep in step with GT3R_SDL_TAG for GT3R_XR in cmake/Dependencies.cmake.
XR_COMMIT=c17963b8ff64ebd51cbc0bac7389dd48a57c1786

# Gradle supplies the SDL source directory to CMake, bypassing FetchContent's patch step.
# Check each patch separately so an existing checkout can pick up a new one. Use SDL as
# the work tree even if a cached copy lacks .git, or Git can silently skip the patch.
apply_sdl_patch() {
  if git -C "$sdl" --work-tree=. apply --reverse --check --ignore-whitespace "$PWD/$1" 2>/dev/null; then
    return
  fi
  if ! git -C "$sdl" --work-tree=. apply --ignore-whitespace "$PWD/$1"; then
    echo "Could not apply ${1##*/}. Move android/$sdl aside and rerun this script to fetch the pinned SDL." >&2
    exit 1
  fi
}

if [ "$1" = "--xr" ]; then
  sdl=third_party/SDL-xr
  if [ ! -d "$sdl" ]; then
    git init -q "$sdl"
    git -C "$sdl" fetch -q --depth 1 https://github.com/libsdl-org/SDL.git "$XR_COMMIT"
    git -C "$sdl" checkout -q FETCH_HEAD
  fi
else
  sdl=third_party/SDL
  if [ ! -d "$sdl" ]; then
    git clone --depth 1 --branch "$TAG" https://github.com/libsdl-org/SDL.git "$sdl"
  fi
  apply_sdl_patch sdl-pipeline-cache.patch
fi

# Both builds sample textures in compute shaders.
apply_sdl_patch ../cmake/patches/sdl-vulkan-compute-sampling.patch
