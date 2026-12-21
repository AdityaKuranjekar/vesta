#!/usr/bin/env bash
set -euo pipefail
branch=${1:?usage: scope.sh <branch> <plan>}
plan=${2:?usage: scope.sh <branch> <plan>}

declared=$(awk '/^---$/{n++; next} n==1 && /^files_modified:/{f=1; next} n==1 && f && /^[[:space:]]*-/{sub(/^[[:space:]]*-[[:space:]]*/, ""); gsub(/["'\'']/, ""); print; next} n==1 && f && !/^[[:space:]]*-/{f=0}' "$plan" | sort -u)
actual=$(git diff --name-only "main...$branch" | sort -u)

extra=$(comm -13 <(echo "$declared") <(echo "$actual") | grep -v '^$' || true)
if [ -n "$extra" ]; then
  echo "scope: files outside files_modified:" >&2
  echo "$extra" >&2
  exit 1
fi
echo "scope: ok"
