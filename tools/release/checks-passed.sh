#!/usr/bin/env bash
# Waits until a run of workflow `build` on a commit has passed the checks, and fails if none will:
#
#   tools/release/checks-passed.sh <owner/repository> <commit> [<run id to leave out>]
#
# The checks are the jobs android, desktop (macos-15), desktop (ubuntu-24.04),
# desktop (windows-2022) and ios. A version tag's run doesn't run them again: its job `checked`
# calls this with the tag's commit, whose push run on master normally ran them. Any other run of
# `build` on the commit counts too (a re-run, a manual run). While a run on the commit is still
# going this waits for it; when every run has ended without passing the checks it fails and names
# the runs to re-run. Needs gh, signed in (GH_TOKEN in CI), with read access to Actions.
set -euo pipefail

repo=${1:?owner/repository} sha=${2:?commit} self=${3:-0}
need='["android","desktop (macos-15)","desktop (ubuntu-24.04)","desktop (windows-2022)","ios"]'
grace=300 # seconds to wait for a run to appear (a tag pushed together with its commit)
start=$SECONDS

while :; do
  going=0 ended=()
  while read -r id status; do
    [ -n "$id" ] || continue
    passed=$(gh api "repos/$repo/actions/runs/$id/jobs?per_page=100" \
      --jq "([.jobs[] | select(.conclusion == \"success\") | .name]) as \$ok | ($need - \$ok | length) == 0")
    if [ "$passed" = true ]; then echo "Run $id passed the checks on $sha."; exit 0; fi
    if [ "$status" = completed ]; then ended+=("$id"); else going=1; fi
  done < <(gh api "repos/$repo/actions/workflows/build.yml/runs?head_sha=$sha&per_page=50" \
             --jq ".workflow_runs[] | select(.id != $self) | \"\(.id) \(.status)\"")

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
