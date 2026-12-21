#!/usr/bin/env bash
# demo-all: run S1, S2, S5, S6, quick S3, quick S4 sequentially and print PASS/FAIL/SKIP table (T256)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/demo/lib.sh
source "$SCRIPT_DIR/lib.sh"

CHECK_ONLY=0
STRICT=0
HOST="${VESTA_DEMO_HOST:-127.0.0.1}"
PORT="${VESTA_DEMO_PORT:-7070}"
TENANT="${VESTA_DEMO_TENANT:-demo}"
TOKEN="${VESTA_DEMO_TOKEN:-demo-token}"
OUT_DIR="$VESTA_ROOT/build/tmp/demo-all"

usage() {
  cat <<'EOF'
Usage: scripts/demo/all.sh [--check] [--strict] [--host HOST] [--port PORT]
                           [--tenant ID] [--token TOKEN] [--out DIR]

Runs scenarios S1, S2, S5, S6, quick S3, and quick S4 sequentially and prints
a PASS/FAIL/SKIP summary table.

Options:
  --check   Offline validation without starting or connecting to vestad
  --strict  Treat SKIP as failure (exit non-zero if any scenario is skipped)
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --check) CHECK_ONLY=1; shift ;;
    --strict) STRICT=1; shift ;;
    --host) HOST="$2"; shift 2 ;;
    --port) PORT="$2"; shift 2 ;;
    --tenant) TENANT="$2"; shift 2 ;;
    --token) TOKEN="$2"; shift 2 ;;
    --out) OUT_DIR="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) vesta_demo_die "unknown argument: $1" ;;
  esac
done

declare -a ROW_ID=()
declare -a ROW_NAME=()
declare -a ROW_STATUS=()
declare -a ROW_DETAIL=()

PASS_COUNT=0
FAIL_COUNT=0
SKIP_COUNT=0

record_result() {
  local id="$1"
  local name="$2"
  local status="$3"
  local detail="$4"
  ROW_ID+=("$id")
  ROW_NAME+=("$name")
  ROW_STATUS+=("$status")
  ROW_DETAIL+=("$detail")
  case "$status" in
    PASS) PASS_COUNT=$((PASS_COUNT + 1)) ;;
    FAIL) FAIL_COUNT=$((FAIL_COUNT + 1)) ;;
    SKIP) SKIP_COUNT=$((SKIP_COUNT + 1)) ;;
  esac
}

print_table() {
  printf '\n'
  printf '%-6s | %-32s | %-6s | %s\n' "ID" "Scenario" "Status" "Detail"
  printf '%-6s-+-%-32s-+-%-6s-+-%s\n' "------" "--------------------------------" "------" "----------------------------------------"
  local i
  for (( i = 0; i < ${#ROW_ID[@]}; i++ )); do
    printf '%-6s | %-32s | %-6s | %s\n' \
      "${ROW_ID[$i]}" "${ROW_NAME[$i]}" "${ROW_STATUS[$i]}" "${ROW_DETAIL[$i]}"
  done
  printf '\nSummary: %d PASS, %d FAIL, %d SKIP\n' "$PASS_COUNT" "$FAIL_COUNT" "$SKIP_COUNT"
}

check_shell_script() {
  local id="$1"
  local name="$2"
  local rel="$3"
  local run_check_flag="$4"
  local path="$VESTA_ROOT/$rel"

  if [[ ! -f "$path" ]]; then
    record_result "$id" "$name" "SKIP" "script not present yet: $rel"
    return 0
  fi

  if ! bash -n "$path"; then
    record_result "$id" "$name" "FAIL" "bash -n syntax error in $rel"
    return 0
  fi

  if [[ "$run_check_flag" -eq 1 ]]; then
    if bash "$path" --check >/dev/null 2>&1; then
      record_result "$id" "$name" "PASS" "$rel syntax + --check ok"
    else
      record_result "$id" "$name" "FAIL" "$rel --check failed"
    fi
  else
    record_result "$id" "$name" "PASS" "$rel syntax ok"
  fi
}

check_python_script() {
  local id="$1"
  local name="$2"
  local rel="$3"
  local path="$VESTA_ROOT/$rel"

  if [[ ! -f "$path" ]]; then
    record_result "$id" "$name" "SKIP" "script not present yet: $rel"
    return 0
  fi

  if python3 -m py_compile "$path" 2>/dev/null; then
    record_result "$id" "$name" "PASS" "$rel py_compile ok"
  else
    record_result "$id" "$name" "FAIL" "$rel py_compile failed"
  fi
}

run_shell_scenario() {
  local id="$1"
  local name="$2"
  local rel="$3"
  shift 3
  local path="$VESTA_ROOT/$rel"

  if [[ ! -f "$path" ]]; then
    record_result "$id" "$name" "SKIP" "missing script: $rel"
    return 0
  fi

  vesta_demo_event all start "scenario=${id}"
  if bash "$path" "$@"; then
    vesta_demo_event all pass "scenario=${id}"
    record_result "$id" "$name" "PASS" "$rel exited 0"
  else
    local rc=$?
    vesta_demo_event all fail "scenario=${id} rc=${rc}"
    record_result "$id" "$name" "FAIL" "$rel exited ${rc}"
  fi
}

tcp_ready() {
  python3 - "$HOST" "$PORT" <<'PY'
import socket, sys
host, port = sys.argv[1], int(sys.argv[2])
try:
    with socket.create_connection((host, port), timeout=1.0):
        sys.exit(0)
except OSError:
    sys.exit(1)
PY
}

run_s5_ambiguous() {
  local script="$VESTA_ROOT/scripts/demo/ambiguous_tool.py"
  if [[ ! -f "$script" ]]; then
    record_result "S5" "Ambiguous tool reconciliation" "SKIP" "missing scripts/demo/ambiguous_tool.py"
    return 0
  fi
  if ! tcp_ready; then
    record_result "S5" "Ambiguous tool reconciliation" "SKIP" "vestad not listening on ${HOST}:${PORT}"
    return 0
  fi

  mkdir -p "$OUT_DIR"
  local ledger_path="$OUT_DIR/s5_ledger.sqlite"
  rm -f "$ledger_path"
  local session_id="demo-s5-$(vesta_demo_epoch)"
  local idem_key="pay-s5-$(vesta_demo_epoch)"

  vesta_demo_event all start "scenario=S5"
  local crash_rc=0
  python3 "$script" \
    --host "$HOST" --port "$PORT" --tenant "$TENANT" --token "$TOKEN" \
    --session "$session_id" --ledger "$ledger_path" --idem-key "$idem_key" \
    --kill-after ledger || crash_rc=$?

  if [[ "$crash_rc" -ne 137 ]]; then
    vesta_demo_event all fail "scenario=S5 stage=crash rc=${crash_rc}"
    record_result "S5" "Ambiguous tool reconciliation" "FAIL" "expected simulated crash exit 137, got ${crash_rc}"
    return 0
  fi

  if python3 "$script" \
    --host "$HOST" --port "$PORT" --tenant "$TENANT" --token "$TOKEN" \
    --session "$session_id" --ledger "$ledger_path" --idem-key "$idem_key"; then
    vesta_demo_event all pass "scenario=S5"
    record_result "S5" "Ambiguous tool reconciliation" "PASS" "reconciled after ledger crash (1 charge)"
  else
    local rc=$?
    vesta_demo_event all fail "scenario=S5 stage=reconcile rc=${rc}"
    record_result "S5" "Ambiguous tool reconciliation" "FAIL" "reconciliation exited ${rc}"
  fi
}

run_s6_retry() {
  local script="$VESTA_ROOT/scripts/demo/retry.py"
  if [[ ! -f "$script" ]]; then
    record_result "S6" "Idempotent retry on lost reply" "SKIP" "missing scripts/demo/retry.py"
    return 0
  fi
  if ! tcp_ready; then
    record_result "S6" "Idempotent retry on lost reply" "SKIP" "vestad not listening on ${HOST}:${PORT}"
    return 0
  fi

  local session_id="demo-s6-$(vesta_demo_epoch)"
  vesta_demo_event all start "scenario=S6"
  if python3 "$script" \
    --host "$HOST" --port "$PORT" --tenant "$TENANT" --token "$TOKEN" \
    --session "$session_id"; then
    vesta_demo_event all pass "scenario=S6"
    record_result "S6" "Idempotent retry on lost reply" "PASS" "retry verified with identical bytes"
  else
    local rc=$?
    vesta_demo_event all fail "scenario=S6 rc=${rc}"
    record_result "S6" "Idempotent retry on lost reply" "FAIL" "retry.py exited ${rc}"
  fi
}

vesta_demo_require_cmd python3

if [[ "$CHECK_ONLY" -eq 1 ]]; then
  vesta_demo_event all check "mode=offline"
  check_shell_script "S1" "Crash mid-commit batch" "scripts/demo/crash_commit.sh" 0
  check_shell_script "S2" "Torn tail vs corruption" "scripts/demo/corruption.sh" 0
  check_python_script "S5" "Ambiguous tool reconciliation" "scripts/demo/ambiguous_tool.py"
  check_python_script "S6" "Idempotent retry on lost reply" "scripts/demo/retry.py"
  check_shell_script "S3" "Tool-wait eviction (quick)" "scripts/demo/toolwait.sh" 1
  check_shell_script "S4" "Noisy tenant quota (quick)" "scripts/demo/noisy.sh" 1
  print_table
  if [[ "$FAIL_COUNT" -gt 0 ]]; then
    vesta_demo_fail all "${FAIL_COUNT} scenario check(s) failed"
  fi
  if [[ "$STRICT" -eq 1 && "$SKIP_COUNT" -gt 0 ]]; then
    vesta_demo_fail all "${SKIP_COUNT} scenario(s) skipped in --strict mode"
  fi
  vesta_demo_pass all "offline --check complete (${PASS_COUNT} pass, ${SKIP_COUNT} skip)"
  exit 0
fi

vesta_demo_event all start "mode=run"
run_shell_scenario "S1" "Crash mid-commit batch" "scripts/demo/crash_commit.sh"
run_shell_scenario "S2" "Torn tail vs corruption" "scripts/demo/corruption.sh"
run_s5_ambiguous
run_s6_retry

if vesta_demo_find_bin sim_runner >/dev/null 2>&1; then
  run_shell_scenario "S3" "Tool-wait eviction (quick)" "scripts/demo/toolwait.sh" --out "$OUT_DIR/s3"
  run_shell_scenario "S4" "Noisy tenant quota (quick)" "scripts/demo/noisy.sh" --out "$OUT_DIR/s4"
else
  record_result "S3" "Tool-wait eviction (quick)" "SKIP" "sim_runner binary not built"
  record_result "S4" "Noisy tenant quota (quick)" "SKIP" "sim_runner binary not built"
fi

print_table
vesta_demo_event all complete "pass=${PASS_COUNT} fail=${FAIL_COUNT} skip=${SKIP_COUNT}"

if [[ "$FAIL_COUNT" -gt 0 ]]; then
  vesta_demo_fail all "${FAIL_COUNT} scenario(s) failed"
fi
if [[ "$STRICT" -eq 1 && "$SKIP_COUNT" -gt 0 ]]; then
  vesta_demo_fail all "${SKIP_COUNT} scenario(s) skipped in --strict mode"
fi

vesta_demo_pass all "demo suite complete (${PASS_COUNT} pass, ${SKIP_COUNT} skip)"
