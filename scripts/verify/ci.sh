#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

mapfile -t files < <(git ls-files '*.cpp' '*.h' '*.hpp' '*.cc' | while read -r f; do [ -f "$f" ] && echo "$f"; done)
if [ "${#files[@]}" -gt 0 ]; then
  clang-format-19 --dry-run --Werror "${files[@]}"
fi

if [ -f scripts/lint/vesta_lint.py ]; then
  python3 scripts/lint/vesta_lint.py
fi

for p in debug asan tsan; do
  cmake --preset "$p"
  cmake --build --preset "$p"
  ctest --preset "$p" --no-tests=ignore
done

scripts/verify/tidy_diff.sh
scripts/verify/syscall_guard.sh

if [ -d sdk/python ] && [ -n "$(find sdk/python -type f ! -name .gitkeep -print -quit)" ]; then
  python3 -m unittest discover sdk/python
fi
