#!/usr/bin/env bash
set -euo pipefail

HOOK_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
COMMIT_MSG="$HOOK_DIR/commit-msg"
PRE_COMMIT="$HOOK_DIR/pre-commit"

TMPDIR="$(mktemp -d)"
trap 'rm -rf "$TMPDIR"' EXIT

pass_msg() {
  local label="$1"
  local body="$2"
  local f="$TMPDIR/msg.txt"
  printf '%s\n' "$body" > "$f"
  if ! "$COMMIT_MSG" "$f" >/dev/null 2>&1; then
    echo "FAIL: expected commit-msg to accept: $label" >&2
    exit 1
  fi
}

fail_msg() {
  local label="$1"
  local body="$2"
  local f="$TMPDIR/msg.txt"
  printf '%s\n' "$body" > "$f"
  if "$COMMIT_MSG" "$f" >/dev/null 2>&1; then
    echo "FAIL: expected commit-msg to reject: $label" >&2
    exit 1
  fi
}

# commit-msg valid cases
pass_msg "T-prefix" "T007: add git hooks and selftest"
pass_msg "ops-prefix" "ops: configure hooksPath"
pass_msg "docs-prefix" "docs: add CONTRIBUTING.md and README"
pass_msg "prose mentioning AI models (R42)" "$(printf 'T007: update review notes\n\nReviewed by Claude, Anthropic, Codex, and Gemini in prose.')"

# commit-msg invalid cases
fail_msg "bad prefix" "fix: wrong prefix"
fail_msg "empty subject" ""
fail_msg "Co-Authored-By trailer" "$(printf 'T007: test\n\nCo-Authored-By: Someone <a@b.com>')"
fail_msg "Generated-by trailer" "$(printf 'T007: test\n\nGenerated-by: Tool')"
fail_msg "Signed-off-by Claude" "$(printf 'T007: test\n\nSigned-off-by: Bot (Claude) <a@b.com>')"
fail_msg "Signed-off-by Anthropic" "$(printf 'T007: test\n\nSigned-off-by: Anthropic <a@b.com>')"
fail_msg "Signed-off-by Codex" "$(printf 'T007: test\n\nSigned-off-by: Codex <a@b.com>')"
fail_msg "Signed-off-by Gemini" "$(printf 'T007: test\n\nSigned-off-by: Gemini <a@b.com>')"

# pre-commit tests in an isolated temp repo
REPO="$TMPDIR/repo"
mkdir -p "$REPO/src" "$REPO/include/vesta" "$REPO/tests/fixtures"
git -C "$REPO" init -q
git -C "$REPO" config user.name "Test"
git -C "$REPO" config user.email "test@example.com"
git -C "$REPO" commit -q --allow-empty -m "init"

# Normal file should pass
echo "int x;" > "$REPO/src/foo.cpp"
git -C "$REPO" add src/foo.cpp
if ! (cd "$REPO" && "$PRE_COMMIT" >/dev/null 2>&1); then
  echo "FAIL: expected pre-commit to allow src/foo.cpp" >&2
  exit 1
fi
git -C "$REPO" reset -q HEAD

# Frozen include/vesta/ should fail without ALLOW_FROZEN=1
echo "// hdr" > "$REPO/include/vesta/foo.hpp"
git -C "$REPO" add include/vesta/foo.hpp
if (cd "$REPO" && ALLOW_FROZEN=0 "$PRE_COMMIT" >/dev/null 2>&1); then
  echo "FAIL: expected pre-commit to block include/vesta/foo.hpp" >&2
  exit 1
fi
if ! (cd "$REPO" && ALLOW_FROZEN=1 "$PRE_COMMIT" >/dev/null 2>&1); then
  echo "FAIL: expected pre-commit to allow include/vesta/foo.hpp with ALLOW_FROZEN=1" >&2
  exit 1
fi
git -C "$REPO" reset -q HEAD

# Frozen tests/fixtures/ should fail without ALLOW_FROZEN=1
echo "data" > "$REPO/tests/fixtures/sample.bin"
git -C "$REPO" add tests/fixtures/sample.bin
if (cd "$REPO" && "$PRE_COMMIT" >/dev/null 2>&1); then
  echo "FAIL: expected pre-commit to block tests/fixtures/sample.bin" >&2
  exit 1
fi
if ! (cd "$REPO" && ALLOW_FROZEN=1 "$PRE_COMMIT" >/dev/null 2>&1); then
  echo "FAIL: expected pre-commit to allow tests/fixtures/sample.bin with ALLOW_FROZEN=1" >&2
  exit 1
fi

echo "PASS: .githooks/selftest.sh"
