#!/bin/sh
# Makes this checkout build as a nightly (docs/dev/RELEASE.md "Nightly builds"), for CI's package
# jobs:
#
#   tools/release/nightly-version.sh 0.9.3 -nightly.20261201
#
# Sets project(GT3Revisited VERSION ...) in CMakeLists.txt to the version, which the game, the macOS
# bundle and Android's versionName / versionCode read, and on CI adds GT3R_VERSION_SUFFIX=<suffix>
# to the job's environment: the package jobs pass it to CMake (-DGT3R_VERSION_SUFFIX) and Gradle
# reads it (android/app/build.gradle). Never committed.
set -eu
[ $# -eq 2 ] || { echo "usage: $0 <x.y.z> <-suffix>" >&2; exit 2; }
version=$1
suffix=$2
echo "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || { echo "version must be x.y.z (got '$version')" >&2; exit 2; }
echo "$suffix" | grep -Eq '^-[A-Za-z0-9.]+$' || { echo "suffix must look like -nightly.20261201 (got '$suffix')" >&2; exit 2; }
cd "$(dirname "$0")/../.."
sed -E "s/^project\(GT3Revisited VERSION [0-9]+\.[0-9]+\.[0-9]+/project(GT3Revisited VERSION $version/" CMakeLists.txt > CMakeLists.txt.new
mv CMakeLists.txt.new CMakeLists.txt
grep -q "^project(GT3Revisited VERSION $version " CMakeLists.txt || { echo "could not set the version in CMakeLists.txt" >&2; exit 1; }
if [ -n "${GITHUB_ENV:-}" ]; then echo "GT3R_VERSION_SUFFIX=$suffix" >> "$GITHUB_ENV"; fi
echo "GT3 Revisited $version$suffix"
