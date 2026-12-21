#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

if ! command -v clang-tidy-19 >/dev/null 2>&1 || [ ! -f build/asan/compile_commands.json ]; then
  echo "tidy_diff: clang-tidy-19 or build/asan/compile_commands.json missing; skipped"
  exit 0
fi

base=main
git rev-parse --verify -q "$base" >/dev/null || base=HEAD
mapfile -t changed < <(git diff --name-only "$base"...HEAD -- 'src/*.cpp' 'apps/*.cpp' | while read -r f; do [ -f "$f" ] && echo "$f"; done)
if [ "${#changed[@]}" -eq 0 ]; then
  echo "tidy_diff: no changed sources"
  exit 0
fi

count=$(clang-tidy-19 -p build/asan --quiet "${changed[@]}" 2>/dev/null | grep -c 'warning:' || true)
baseline=0
[ -f scripts/verify/tidy_baseline.txt ] && baseline=$(cat scripts/verify/tidy_baseline.txt)
echo "tidy_diff: warnings=$count baseline=$baseline"
[ "$count" -le "$baseline" ]
