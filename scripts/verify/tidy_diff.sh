#!/usr/bin/env bash
set -euo pipefail
cd "$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
root="$PWD"
tidy="${CLANG_TIDY:-clang-tidy-19}"

if ! command -v "$tidy" >/dev/null 2>&1 || [ ! -f build/asan/compile_commands.json ]; then
  echo "tidy_diff: $tidy or build/asan/compile_commands.json missing; skipped"
  exit 0
fi

ref=origin/main
git rev-parse --verify -q "$ref" >/dev/null || ref=main
git rev-parse --verify -q "$ref" >/dev/null || ref=HEAD
base=$(git merge-base "$ref" HEAD)
mapfile -t changed < <(git diff --name-only --diff-filter=d "$base" HEAD -- 'src/*.cpp' 'apps/*.cpp')
if [ "${#changed[@]}" -eq 0 ]; then
  echo "tidy_diff: no changed sources"
  exit 0
fi

tmp=$(mktemp -d)
trap 'git -C "$root" worktree remove --force "$tmp/base" >/dev/null 2>&1 || true; rm -rf "$tmp"' EXIT
git worktree add -q --detach "$tmp/base" "$base"
[ ! -f .clang-tidy ] || cp .clang-tidy "$tmp/base/.clang-tidy"
mkdir "$tmp/db"
sed -e "s#$root/#$tmp/base/#g" -e "s#$tmp/base/build/#$root/build/#g" \
  build/asan/compile_commands.json >"$tmp/db/compile_commands.json"

diagnostics() {
  local tree="$1" db="$2" status=0
  shift 2
  [ "$#" -gt 0 ] || return 0
  (cd "$tree" && "$tidy" -p "$db" --quiet "$@") >"$tmp/raw" 2>/dev/null || status=$?
  if [ "$status" -gt 1 ]; then
    echo "tidy_diff: $tidy exited with $status" >&2
    exit "$status"
  fi
  { grep -E ':[0-9]+:[0-9]+: (warning|error):' "$tmp/raw" || true; } |
    sed -e "s#$tree/##g" -e "s#$root/##g" | sort -u | sed -E 's#:[0-9]+:[0-9]+:#:#' | sort
}

existing=()
for f in "${changed[@]}"; do
  [ ! -f "$tmp/base/$f" ] || existing+=("$f")
done

diagnostics "$tmp/base" "$tmp/db" "${existing[@]}" >"$tmp/before"
diagnostics "$root" "$root/build/asan" "${changed[@]}" >"$tmp/after"
comm -13 "$tmp/before" "$tmp/after" >"$tmp/added"

added=$(wc -l <"$tmp/added")
echo "tidy_diff: base=$(wc -l <"$tmp/before") head=$(wc -l <"$tmp/after") added=$added"
cat "$tmp/added"
[ "$added" -eq 0 ]
