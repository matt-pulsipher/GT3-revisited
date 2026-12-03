#!/usr/bin/env bash
# Prints a version's release notes, the section of docs/RELEASE_NOTES.md headed
# "# GT3 Revisited x.y.z", for the draft release of tag vx.y.z:
#
#   tools/release/release-notes.sh <tag> [<owner/repository>]
#
# Links to other files (COMPATIBILITY.md) become links to them at the tag on GitHub when the repository
# is given, so they work on the Releases page. Prints nothing when the file has no such section.
set -euo pipefail

tag=${1:?tag, e.g. v0.9.3} repo=${2:-}
notes="$(dirname "$0")/../../docs/RELEASE_NOTES.md"

awk -v head="# GT3 Revisited ${tag#v}" '
  $0 == head { on = 1; next }
  on && /^# GT3 Revisited / { exit }
  on' "$notes" |
  sed -e '/./,$!d' | # (no blank lines before the first line)
  if [ -n "$repo" ]; then
    TAG=$tag REPO=$repo perl -pe 's{\]\((?![a-z]+:|#|/)([^)\s]+)\)}{](https://github.com/$ENV{REPO}/blob/$ENV{TAG}/docs/$1)}g'
  else cat; fi |
  perl -0pe 's/\s+\z/\n/; s/\A\n\z//'
