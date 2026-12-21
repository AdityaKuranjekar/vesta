#!/usr/bin/env bash
# demo-noisy: S4 noisy-neighbor tenant isolation quick run (T258)

set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
# shellcheck source=scripts/demo/lib.sh
source "$SCRIPT_DIR/lib.sh"

CHECK_ONLY=0
SEED=1
SESSIONS=100
DURATION=10
BUDGET=25
COLD_MS=50
POLICY="retention"
OUT_DIR="$VESTA_ROOT/build/tmp/demo-s4"

usage() {
  cat <<'EOF'
Usage: scripts/demo/noisy.sh [--check] [--seed N] [--sessions N] [--duration S]
                             [--budget PCT] [--cold MS] [--policy NAME] [--out DIR]
EOF
}

while [[ $# -gt 0 ]]; do
  case "$1" in
    --check) CHECK_ONLY=1; shift ;;
    --seed) SEED="$2"; shift 2 ;;
    --sessions) SESSIONS="$2"; shift 2 ;;
    --duration) DURATION="$2"; shift 2 ;;
    --budget) BUDGET="$2"; shift 2 ;;
    --cold) COLD_MS="$2"; shift 2 ;;
    --policy) POLICY="$2"; shift 2 ;;
    --out) OUT_DIR="$2"; shift 2 ;;
    -h|--help) usage; exit 0 ;;
    *) vesta_demo_die "unknown argument: $1" ;;
  esac
done

TRACEGEN="$VESTA_ROOT/scripts/bench/tracegen.py"

if [[ "$CHECK_ONLY" -eq 1 ]]; then
  vesta_demo_require_cmd python3
  [[ -f "$TRACEGEN" ]] || vesta_demo_die "missing trace generator: $TRACEGEN"
  python3 -m py_compile "$TRACEGEN"
  vesta_demo_event s4 check "tracegen=ok"
  if sim_bin="$(vesta_demo_find_bin sim_runner 2>/dev/null)"; then
    vesta_demo_log "sim_runner found: $sim_bin"
  else
    vesta_demo_log "sim_runner is required for a live run"
  fi
  vesta_demo_pass s4 "noisy.sh --check ok"
  exit 0
fi

vesta_demo_require_cmd python3
[[ -f "$TRACEGEN" ]] || vesta_demo_die "missing trace generator: $TRACEGEN"

SIM_RUNNER="$(vesta_demo_find_bin sim_runner)" || vesta_demo_fail s4 "build sim_runner or set VESTA_BIN_DIR"

mkdir -p "$OUT_DIR"
CLEAN_TRACE="$OUT_DIR/s4_clean_seed${SEED}.jsonl"
NOISY_TRACE="$OUT_DIR/s4_noisy_seed${SEED}.jsonl"

vesta_demo_event s4 start "seed=${SEED} policy=${POLICY} budget=${BUDGET} cold_ms=${COLD_MS}"
vesta_demo_log "generating S4 baseline and noisy traces (seed=$SEED, sessions=$SESSIONS, duration=${DURATION}s)"
python3 "$TRACEGEN" --seed "$SEED" --sessions "$SESSIONS" --duration "$DURATION" --output "$CLEAN_TRACE" >/dev/null

python3 - "$CLEAN_TRACE" "$NOISY_TRACE" <<'TRACE'
import json
import sys

clean_path, noisy_path = sys.argv[1:]
tenant_a_resumes = 0
tenant_b_sessions = 0
with open(clean_path, encoding="utf-8") as original:
    events = [json.loads(line) for line in original]

with open(clean_path, "w", encoding="utf-8") as clean, open(noisy_path, "w", encoding="utf-8") as noisy:
    for event in events:
        if event["tenant"] == "tenant-a" and event.get("reason") == "resume":
            tenant_a_resumes += 1
        if event["tenant"] == "tenant-b":
            # Still execute tenant-b reads. Only tenant-a contributes to resume percentiles.
            if event.get("reason") == "resume":
                event["reason"] = "active"
            tenant_b_sessions += event["op"] == "create"
        clean.write(json.dumps(event) + "\n")
        if event["tenant"] == "tenant-b" and event["lifecycle"] != "COMPLETE":
            event["lifecycle"] = "WAITING_TOOL"
            if event["op"] == "set_lifecycle":
                event["expected_resume_at_ms"] = event["ts_ms"] + 30_000
        noisy.write(json.dumps(event) + "\n")

if not tenant_a_resumes or not tenant_b_sessions:
    sys.exit("S4 requires tenant-a resume reads and tenant-b sessions; increase --sessions or --duration")
TRACE

RESULTS_CSV="$OUT_DIR/s4_results.csv"
printf 'condition,%s\n' "$VESTA_SIM_HEADER" > "$RESULTS_CSV"
printf 'S4 equal tenant quotas at %s%% total cache budget (policy=%s, simulated cold tier=%s ms)\n' \
  "$BUDGET" "$POLICY" "$COLD_MS"
printf 'Tenant-b keeps active sessions marked WAITING_TOOL in the noisy run.\n'

for condition in baseline noisy; do
  trace="$CLEAN_TRACE"
  if [[ "$condition" == noisy ]]; then
    trace="$NOISY_TRACE"
  fi
  row="$("$SIM_RUNNER" --trace "$trace" --policy "$POLICY" --budget "$BUDGET" --cold "$COLD_MS" --seed "$SEED" --tenant tenant-a)"
  vesta_demo_sim_headline "$condition" "$row" "Tenant-a resume stall" || vesta_demo_fail s4 "invalid simulator result"
  printf '%s,%s\n' "$condition" "$row" >> "$RESULTS_CSV"
done

if ! awk -F, 'NR == 2 { hit=$6; bytes=$7; p50=$8; p95=$9; p99=$10 }
              NR == 3 { exit !($6 == hit && $7 == bytes && $8 == p50 && $9 == p95 && $10 == p99) }' "$RESULTS_CSV"; then
  vesta_demo_fail s4 "tenant-a hit rate or resume percentiles changed under tenant-b pressure"
fi

vesta_demo_event s4 complete "policy=${POLICY}"
vesta_demo_pass s4 "tenant-a hit rate and resume percentiles unchanged (${RESULTS_CSV})"
