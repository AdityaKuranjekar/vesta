#!/usr/bin/env bash
# demo-toolwait: S3 tool-wait cache retention quick run (T258)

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
POLICIES="lru gdsf retention prefetch"
OUT_DIR="$VESTA_ROOT/build/tmp/demo-s3"

usage() {
  cat <<'EOF'
Usage: scripts/demo/toolwait.sh [--check] [--seed N] [--sessions N] [--duration S]
                                [--budget PCT] [--cold MS] [--policies "lru gdsf retention prefetch"]
                                [--out DIR]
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
    --policies) POLICIES="$2"; shift 2 ;;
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
  vesta_demo_event s3 check "tracegen=ok"
  if sim_bin="$(vesta_demo_find_bin sim_runner 2>/dev/null)"; then
    vesta_demo_log "sim_runner found: $sim_bin"
  else
    vesta_demo_log "sim_runner is required for a live run"
  fi
  vesta_demo_pass s3 "toolwait.sh --check ok"
  exit 0
fi

vesta_demo_require_cmd python3
[[ -f "$TRACEGEN" ]] || vesta_demo_die "missing trace generator: $TRACEGEN"

SIM_RUNNER="$(vesta_demo_find_bin sim_runner)" || vesta_demo_fail s3 "build sim_runner or set VESTA_BIN_DIR"

mkdir -p "$OUT_DIR"
TRACE_PATH="$OUT_DIR/s3_seed${SEED}.jsonl"

vesta_demo_event s3 start "seed=${SEED} budget=${BUDGET} cold_ms=${COLD_MS}"
vesta_demo_log "generating S3 quick trace (seed=$SEED, sessions=$SESSIONS, duration=${DURATION}s)"
TRACE_SHA="$(python3 "$TRACEGEN" --seed "$SEED" --sessions "$SESSIONS" --duration "$DURATION" --output "$TRACE_PATH")"
vesta_demo_log "trace sha256=$TRACE_SHA"

RESULTS_CSV="$OUT_DIR/s3_results.csv"
printf '%s\n' "$VESTA_SIM_HEADER" > "$RESULTS_CSV"
printf 'S3 resume stalls with a simulated %s ms cold tier and %s%% cache budget\n' "$COLD_MS" "$BUDGET"
read -r -a policies <<< "$POLICIES"
(( ${#policies[@]} > 0 )) || vesta_demo_die "provide at least one policy"

for policy in "${policies[@]}"; do
  row="$("$SIM_RUNNER" --trace "$TRACE_PATH" --policy "$policy" --budget "$BUDGET" --cold "$COLD_MS" --seed "$SEED")"
  vesta_demo_sim_headline "$policy" "$row" "Resume stall" || vesta_demo_fail s3 "invalid simulator result"
  printf '%s\n' "$row" >> "$RESULTS_CSV"
done

vesta_demo_event s3 complete "policies=${POLICIES}"
vesta_demo_pass s3 "completed S3 quick run (${RESULTS_CSV})"
