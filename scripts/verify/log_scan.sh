#!/usr/bin/env bash
set -euo pipefail
cd "$(dirname "$0")/../.."

LOG_DIR=build/log_scan
LOG="$LOG_DIR/it-ops.log"
TOKENS=("test-secret")
if [ -n "${VESTA_SCAN_TOKENS:-}" ]; then
  read -r -a extra <<< "$VESTA_SCAN_TOKENS"
  TOKENS+=("${extra[@]}")
fi

cmake --preset asan
cmake --build --preset asan
mkdir -p "$LOG_DIR"

ctest --preset asan -R 'IT-OPS' --no-tests=error -V > "$LOG" 2>&1

for token in "${TOKENS[@]}"; do
  if grep -F -q -- "$token" "$LOG"; then
    echo "log_scan: FAIL token leaked into test logs: $LOG" >&2
    exit 1
  fi
done

echo "log_scan: PASS no test tokens in $LOG"
