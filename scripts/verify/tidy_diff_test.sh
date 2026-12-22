#!/usr/bin/env bash
set -euo pipefail
script="$(cd "$(dirname "$0")" && pwd)/tidy_diff.sh"
tidy="${CLANG_TIDY:-clang-tidy-19}"
command -v "$tidy" >/dev/null 2>&1 || { echo "tidy_diff_test: $tidy missing; skipped"; exit 0; }

repo=$(mktemp -d)
trap 'rm -rf "$repo"' EXIT
cd "$repo"
git init -q -b main
git config user.name test
git config user.email test@example.invalid
mkdir -p src scripts/verify build/asan build/dep/include
printf 'inline int dep_value() { return 4321; }\n' >build/dep/include/dep.h
cp "$script" scripts/verify/tidy_diff.sh
printf "Checks: '-*,readability-magic-numbers'\nHeaderFilterRegex: '(include|src)/.*'\n" >.clang-tidy
printf '#include "dep.h"\nint old_value() { return 1234; }\n' >src/a.cpp
printf '[{"directory":"%s/build/asan","command":"clang++ -I%s/build/dep/include -c %s/src/a.cpp","file":"%s/src/a.cpp"}]\n' \
  "$repo" "$repo" "$repo" "$repo" >build/asan/compile_commands.json
git add .clang-tidy src scripts
git commit -q -m base
git checkout -q -b change

printf '\nint other_value() { return 0; }\n' >>src/a.cpp
git commit -q -am touch
bash scripts/verify/tidy_diff.sh || { echo "tidy_diff_test: FAIL pre-existing warning was reported"; exit 1; }

printf 'int new_value() { return 5678; }\n' >>src/a.cpp
git commit -q -am add
if bash scripts/verify/tidy_diff.sh; then
  echo "tidy_diff_test: FAIL new warning was not reported"
  exit 1
fi
echo "tidy_diff_test: PASS"
