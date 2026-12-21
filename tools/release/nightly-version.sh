#!/bin/sh
# Makes this job's builds a nightly (docs/dev/RELEASE.md "Nightly builds"), for CI's package jobs:
#
#   tools/release/nightly-version.sh 0.9.3 -nightly.20261201
#
# Adds to the job's environment (GITHUB_ENV; without one, prints them):
#   GT3R_VERSION_NUMBER=<x.y.z>   instead of CMakeLists.txt's project(... VERSION)
#   GT3R_VERSION_SUFFIX=<suffix>
#   GT3R_SOURCE_BRANCH=master     the nightly's commit is master's, checked out by its hash
# The package jobs pass the version to CMake (-DGT3R_VERSION_NUMBER, -DGT3R_VERSION_SUFFIX) and
# Gradle reads it (android/app/build.gradle). No file of the checkout changes.
set -eu
[ $# -eq 2 ] || { echo "usage: $0 <x.y.z> <-suffix>" >&2; exit 2; }
version=$1
suffix=$2
echo "$version" | grep -Eq '^[0-9]+\.[0-9]+\.[0-9]+$' || { echo "version must be x.y.z (got '$version')" >&2; exit 2; }
echo "$suffix" | grep -Eq '^-[A-Za-z0-9.]+$' || { echo "suffix must look like -nightly.20261201 (got '$suffix')" >&2; exit 2; }
{
  echo "GT3R_VERSION_NUMBER=$version"
  echo "GT3R_VERSION_SUFFIX=$suffix"
  echo "GT3R_SOURCE_BRANCH=master"
} >> "${GITHUB_ENV:-/dev/stdout}"
echo "GT3 Revisited $version$suffix"
