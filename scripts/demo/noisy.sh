#!/usr/bin/env bash
# demo-noisy: S4 noisy-neighbor tenant isolation quick run skeleton (T258)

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
  python3 "$TRACEGEN" --help | grep -q -- '--noisy' \
    || vesta_demo_die "tracegen.py missing --noisy flag"
  vesta_demo_event s4 check "tracegen=ok noisy_flag=ok"
  if sim_bin="$(vesta_demo_find_bin sim_runner 2>/dev/null)"; then
    vesta_demo_log "sim_runner found: $sim_bin"
  else
    vesta_demo_log "sim_runner not built yet (expected until T206); skeleton check ok"
  fi
  vesta_demo_pass s4 "noisy.sh --check ok"
  exit 0
fi

vesta_demo_require_cmd python3
[[ -f "$TRACEGEN" ]] || vesta_demo_die "missing trace generator: $TRACEGEN"

SIM_RUNNER="$(vesta_demo_find_bin sim_runner || true)"
if [[ -z "$SIM_RUNNER" ]]; then
  vesta_demo_fail s4 "sim_runner binary not found; build target sim_runner (T206) first"
fi

mkdir -p "$OUT_DIR"
CLEAN_TRACE="$OUT_DIR/s4_clean_seed${SEED}.jsonl"
NOISY_TRACE="$OUT_DIR/s4_noisy_seed${SEED}.jsonl"

vesta_demo_event s4 start "seed=${SEED} policy=${POLICY} budget=${BUDGET} cold_ms=${COLD_MS}"
vesta_demo_log "generating S4 baseline and noisy traces (seed=$SEED, sessions=$SESSIONS, duration=${DURATION}s)"
CLEAN_SHA="$(python3 "$TRACEGEN" --seed "$SEED" --sessions "$SESSIONS" --duration "$DURATION" --output "$CLEAN_TRACE")"
NOISY_SHA="$(python3 "$TRACEGEN" --seed "$SEED" --sessions "$SESSIONS" --duration "$DURATION" --noisy --output "$NOISY_TRACE")"
vesta_demo_log "clean sha256=$CLEAN_SHA noisy sha256=$NOISY_SHA"

RESULTS_CSV="$OUT_DIR/s4_results.csv"
: > "$RESULTS_CSV"

vesta_demo_log "running baseline cell (policy=$POLICY)"
"$SIM_RUNNER" --trace "$CLEAN_TRACE" --policy "$POLICY" --budget "$BUDGET" --cold "$COLD_MS" --seed "$SEED" \
  | tee -a "$RESULTS_CSV"

vesta_demo_log "running noisy-tenant cell (policy=$POLICY, tenant-b noisy)"
"$SIM_RUNNER" --trace "$NOISY_TRACE" --policy "$POLICY" --budget "$BUDGET" --cold "$COLD_MS" --seed "$SEED" \
  | tee -a "$RESULTS_CSV"

vesta_demo_event s4 complete "policy=${POLICY}"
vesta_demo_pass s4 "completed S4 noisy-neighbor quick run (${RESULTS_CSV})"
