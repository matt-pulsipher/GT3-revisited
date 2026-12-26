#!/usr/bin/env bash
# Waits until a run of workflow `build` on a commit has passed the checks, and fails if none will:
#
#   tools/release/checks-passed.sh <owner/repository> <commit> [<run id to leave out>]
#
# The checks are the jobs android, desktop (macos-15), desktop (ubuntu-24.04),
# and desktop (windows-2022). The unsigned iOS build is advisory. The version tag job `checked`
# calls this with the tag's commit, whose push run on master normally ran them.
# GitHub Mac runner shortages can defer the macOS check. Manual runs and reruns count too.
# This waits for outstanding runs. When none can pass, it fails and names
# the runs to re-run. Needs gh, signed in (GH_TOKEN in CI), with read access to Actions and checks.
set -euo pipefail

repo=${1:?owner/repository} sha=${2:?commit} self=${3:-0}
gate="$(dirname "$0")/release_gate.py"
grace=300 # seconds to wait for a run to appear (a tag pushed together with its commit)
start=$SECONDS

while :; do
  going=0 ended=() deferred='' candidate='' blocked=0
  while read -r id status; do
    [ -n "$id" ] || continue
    result=$(python3 "$gate" "$repo" "$id")
    if [ "$result" = passed ]; then echo "Run $id passed the checks on $sha."; exit 0; fi
    if [ "$result" = blocked ]; then
      blocked=1
    elif [ "$result" != absent ] && [ -z "$candidate" ]; then
      candidate=$id deferred=$result
    fi
    # A confirmed Mac shortage settles this run's required checks even if iOS is queued.
    if [ "$status" = completed ]; then
      ended+=("$id")
    elif [ "$result" = absent ] || [ "$result" = blocked ]; then
      going=1
    fi
  done < <(gh api "repos/$repo/actions/workflows/build.yml/runs?head_sha=$sha&per_page=50" \
             --jq ".workflow_runs[] | select(.id != $self) | \"\(.id) \(.status)\"")

  # Prefer a fully checked run and let any other checks on this commit finish.
  if [ "$going" = 0 ] && [ "$blocked" = 0 ] && [ -n "$candidate" ]; then
    echo "::warning::Run $candidate on $sha deferred $deferred because GitHub could not allocate a Mac."
    exit 0
  fi
  if [ "$going" = 0 ] && [ $((SECONDS - start)) -ge "$grace" ]; then
    if [ ${#ended[@]} -eq 0 ]; then
      echo "::error::No run of build on $sha. Run the checks: gh workflow run build.yml --ref <branch at $sha>, then re-run this job."
    else
      echo "::error::No run on $sha passed the checks. Re-run the failed or cancelled checks (gh run rerun <id> --failed) of: ${ended[*]}; then re-run this job."
    fi
    exit 1
  fi
  sleep 60
done
